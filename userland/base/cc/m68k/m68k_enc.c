/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The m68k instruction encoder of the assembler (the integer instruction
 * set of the 68020 and later, which the 68030 and 68040 share, and the
 * floating point instructions of the 68881, the 68882 and the 68040): Motorola
 * operands into the 16-bit words of an instruction, the fixups of fields
 * that hold symbols, the operand parser, and the canonical text of an
 * instruction.
 *
 * An instruction is a sequence of 16-bit words, each stored big endian: the
 * operation word, then the extension words of its operands in the order the
 * operands are encoded (for move, the source's first, then the
 * destination's).  An operand's extension words are the brief or full
 * extension word of an indexed mode with its base displacement, a
 * displacement or an address, or an immediate value.
 *
 * Branches are never relaxed: a branch without a size suffix is the word
 * form, and the suffixes .s (or .b), .w and .l choose the 8-bit, 16-bit and
 * 32-bit displacement.  An 8-bit displacement of 0 or -1 is not accepted,
 * because the hardware reads those values as the markers of the 16-bit and
 * 32-bit forms.
 *
 * A size suffix may be left out; the instruction then has the word size,
 * except divsl.l, divul.l, extb.l, lea, pea and moveq, which are long only.
 * The instruction forms are never exchanged for shorter ones: move to an
 * address register is the one conversion (it is movea), as the assembler's
 * input uses it, and add, sub and cmp with an address register as the
 * destination are adda, suba and cmpa.
 *
 * A displacement of the base (An) or (PC) mode is 16 bits.  An indexed mode
 * whose displacement fits 8 bits uses the brief extension word; any other
 * indexed displacement (a larger constant, or a symbol) uses the full
 * extension word with a 16-bit or a 32-bit base displacement.  The memory
 * indirect modes are not encoded.  The size of an index register (.w or .l) must
 * be written, because assemblers disagree on the size that is meant when it is
 * left out.
 *
 * A PC-relative field holds the distance from the program counter, which is
 * the address of the first extension word of the operand (the address of
 * the instruction plus 2 for an operation word followed by the operand, or
 * plus 4 when another word comes between), and a branch counts from the
 * address of the instruction plus 2.  A fixup of a PC-relative field
 * carries the distance from that program counter to the field (pc_bias),
 * which the assembler adds to the addend: the relocation counts from the
 * field.  An operand of kind M68K_OPD_TARGET that is a constant is a
 * distance from the start of the instruction (as the text ".+N" writes it)
 * and is encoded directly.
 *
 * A floating point instruction is the operation word (1111 001 and the
 * effective address field), the command word, then the extension words of the
 * effective address.  The command word holds the class of the instruction (a
 * register to register operation, a memory to register operation, a register
 * to memory move, a move of a control register, or a move of several
 * registers), the data format or the source register, the destination
 * register and the operation.  A floating point operation takes the operand
 * format as its size suffix, extended when none is written; between two
 * floating point registers only extended is accepted.  The operations of the
 * 68881 that the 68040 only emulates (the transcendental functions, fint,
 * fmod, fmovecr and the others) and the 68040's own single and double
 * precision forms (fsadd, fdmove and the like) are accepted; the packed
 * decimal format, fdbcc, ftrapcc, fsave and frestore are not.  An immediate
 * operand of the single or double format is written as the bits of the value
 * (#0x3f800000); an extended immediate cannot be held by an expression and is
 * refused.
 *
 * Values referenced: [M68KPRM] M68000 Family Programmer's Reference Manual
 * 1992, Section 2 (the effective address modes and the brief and full
 * extension word formats, Figure 2-2 and Table 2-1), Section 4 (each
 * instruction's format, size field and opmode tables) and Section 8
 * (the instruction format summary); for the floating point instructions also
 * Section 3 (Table 3-23, the conditional predicates) and Section 5 (each
 * instruction's format and opmode).  The relocation types are the
 * ZC_R_68K_* numbers of lib/zc_elf.h.
 */

#include <string.h>
#include <stdint.h>
#include <stdio.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "m68k/m68k.h"

/* The size of the buffer a mnemonic is copied into and folded to lower case. */
#define M68K_MNEMONIC_SIZE	24

/* The most 16-bit words an instruction can have: the type of the array in struct m68k_encoded. */
#define M68K_MAX_WORDS		M68K_ENC_MAX_WORDS

/* The most fixups one instruction can have: the size of the array in struct m68k_encoded. */
#define M68K_MAX_FIXUPS		2U

/* The mode field of an effective address ([M68KPRM] 2.2, the mode column of the tables). */
#define M68K_MODE_DREG		0U
#define M68K_MODE_AREG		1U
#define M68K_MODE_IND		2U
#define M68K_MODE_POSTINC	3U
#define M68K_MODE_PREDEC	4U
#define M68K_MODE_DISP		5U
#define M68K_MODE_INDEX		6U
#define M68K_MODE_OTHER		7U

/* The register field of mode 7 ([M68KPRM] 2.2). */
#define M68K_REG_ABS_W		0U
#define M68K_REG_ABS_L		1U
#define M68K_REG_PC_DISP	2U
#define M68K_REG_PC_INDEX	3U
#define M68K_REG_IMM		4U

/* The classes of effective address an instruction can accept, one bit per addressing mode. */
#define M68K_EA_DREG		0x001U
#define M68K_EA_AREG		0x002U
#define M68K_EA_IND		0x004U
#define M68K_EA_POSTINC		0x008U
#define M68K_EA_PREDEC		0x010U
#define M68K_EA_DISP		0x020U
#define M68K_EA_INDEX		0x040U
#define M68K_EA_ABS_W		0x080U
#define M68K_EA_ABS_L		0x100U
#define M68K_EA_PC_DISP		0x200U
#define M68K_EA_PC_INDEX	0x400U
#define M68K_EA_IMM		0x800U

/* The memory modes a write can reach ("memory alterable" in [M68KPRM]). */
#define M68K_EA_MEMORY_ALTERABLE	(M68K_EA_IND | M68K_EA_POSTINC | M68K_EA_PREDEC | M68K_EA_DISP | M68K_EA_INDEX | M68K_EA_ABS_W | M68K_EA_ABS_L)

/* The modes a write to data can reach ("data alterable"). */
#define M68K_EA_DATA_ALTERABLE		(M68K_EA_DREG | M68K_EA_MEMORY_ALTERABLE)

/* The modes a write can reach, including an address register ("alterable"). */
#define M68K_EA_ALTERABLE		(M68K_EA_DATA_ALTERABLE | M68K_EA_AREG)

/* The control modes: an address without a side effect ("control"). */
#define M68K_EA_CONTROL			(M68K_EA_IND | M68K_EA_DISP | M68K_EA_INDEX | M68K_EA_ABS_W | M68K_EA_ABS_L | M68K_EA_PC_DISP | M68K_EA_PC_INDEX)

/* The modes of a data operand: everything but an address register ("data"). */
#define M68K_EA_DATA			(M68K_EA_DREG | M68K_EA_MEMORY_ALTERABLE | M68K_EA_PC_DISP | M68K_EA_PC_INDEX | M68K_EA_IMM)

/* Every mode ("all"). */
#define M68K_EA_ALL			(M68K_EA_DATA | M68K_EA_AREG)

/* The memory modes of the compare-immediate destination: data modes but not an immediate value. */
#define M68K_EA_DATA_NO_IMMEDIATE	(M68K_EA_DATA & ~M68K_EA_IMM)

/* The modes movem accepts for a register-to-memory transfer and for a memory-to-register transfer. */
#define M68K_EA_MOVEM_STORE		(M68K_EA_IND | M68K_EA_PREDEC | M68K_EA_DISP | M68K_EA_INDEX | M68K_EA_ABS_W | M68K_EA_ABS_L)
#define M68K_EA_MOVEM_LOAD		(M68K_EA_IND | M68K_EA_POSTINC | M68K_EA_DISP | M68K_EA_INDEX | M68K_EA_ABS_W | M68K_EA_ABS_L | M68K_EA_PC_DISP | M68K_EA_PC_INDEX)

/* The operand sizes an instruction can take, as a set. */
#define M68K_SZ_B		1U
#define M68K_SZ_W		2U
#define M68K_SZ_L		4U
#define M68K_SZ_BWL		(M68K_SZ_B | M68K_SZ_W | M68K_SZ_L)
#define M68K_SZ_WL		(M68K_SZ_W | M68K_SZ_L)

/* The flags of a table row. */
#define M68K_F_ADDRESS_FORM	0x01U	/* arith: an address register destination makes the adda or suba form */
#define M68K_F_AN_SOURCE	0x02U	/* arith: an address register is a legal source */
#define M68K_F_MULTIPLY		0x04U	/* muldiv: multiply, not divide */
#define M68K_F_SIGNED		0x08U	/* muldiv: signed */
#define M68K_F_LONG_ONLY	0x10U	/* muldiv: divsl and divul, which have the long form only */
#define M68K_F_COMPARE		0x20U	/* immediate: cmpi, which reads its destination and accepts PC-relative modes */
#define M68K_F_FP_MONADIC	0x40U	/* floating point operation: one register may be written for the source and the destination */

/* The relocation types and numbers the fixups use, for the field sizes of the m68k. */
#define M68K_RELOC_32		ZC_R_68K_32
#define M68K_RELOC_16		ZC_R_68K_16
#define M68K_RELOC_PC32		ZC_R_68K_PC32
#define M68K_RELOC_PC16		ZC_R_68K_PC16
#define M68K_RELOC_PC8		ZC_R_68K_PC8
#define M68K_RELOC_TLS_LE32	ZC_R_68K_TLS_LE32

/* The relocation modifier of the operand syntax: the offset of a thread-local symbol from the thread pointer, written x@TLSLE. */
#define M68K_MOD_TLSLE		1U

/* The largest unsigned 32-bit value, as the signed type the range checks use. */
#define M68K_UINT32_MAX		((int64_t)0xFFFFFFFFU)

/* The nop word, which pads code ([M68KPRM] NOP). */
#define M68K_NOP_WORD		0x4E71U

/*
 * The instruction families: the instructions that are encoded by one
 * function, differing in a number of the table row.
 */
enum m68k_family {
	M68K_FAMILY_NONE,
	M68K_FAMILY_MOVE,
	M68K_FAMILY_MOVEA,
	M68K_FAMILY_MOVEQ,
	M68K_FAMILY_LEA,
	M68K_FAMILY_PEA,
	M68K_FAMILY_UNARY,
	M68K_FAMILY_TST,
	M68K_FAMILY_ARITH,
	M68K_FAMILY_EOR,
	M68K_FAMILY_CMP,
	M68K_FAMILY_ADDRESS,
	M68K_FAMILY_IMMEDIATE,
	M68K_FAMILY_QUICK,
	M68K_FAMILY_EXTENDED,
	M68K_FAMILY_MULDIV,
	M68K_FAMILY_SHIFT,
	M68K_FAMILY_EXT,
	M68K_FAMILY_SWAP,
	M68K_FAMILY_CAS,
	M68K_FAMILY_SCC,
	M68K_FAMILY_BRANCH,
	M68K_FAMILY_JUMP,
	M68K_FAMILY_LINK,
	M68K_FAMILY_UNLK,
	M68K_FAMILY_MOVEM,
	M68K_FAMILY_TRAP,
	M68K_FAMILY_NOARG,
	M68K_FAMILY_FARITH,
	M68K_FAMILY_FTST,
	M68K_FAMILY_FMOVE,
	M68K_FAMILY_FMOVECR,
	M68K_FAMILY_FSINCOS,
	M68K_FAMILY_FMOVEM,
	M68K_FAMILY_FBRANCH,
	M68K_FAMILY_FSCC,
	M68K_FAMILY_FNOP
};

/*
 * What a mnemonic means to the encoder: its family, the number the family
 * needs (an opcode base, a condition, a shift kind) and its flags.  A table
 * row and a condition-code mnemonic (beq, sne) are both resolved to one.
 */
struct m68k_form {
	enum m68k_family family;
	unsigned param;
	unsigned flags;
};

/*
 * One row of the mnemonic table.
 */
struct m68k_mnemonic_row {
	const char *name;
	enum m68k_family family;
	unsigned param;
	unsigned flags;
};

/*
 * One condition name and its code in the condition field of Bcc and Scc
 * ([M68KPRM] Table 3-19 and the Bcc and Scc instruction pages).
 */
struct m68k_condition_name {
	const char *name;
	unsigned code;
};

/*
 * The kind of a register an operand names.
 */
enum m68k_register_kind {
	M68K_RK_DATA,
	M68K_RK_ADDRESS,
	M68K_RK_FLOAT,
	M68K_RK_FPCR,
	M68K_RK_FPSR,
	M68K_RK_FPIAR,
	M68K_RK_PC
};

/*
 * A register read from the text: which file it belongs to and its number.
 */
struct m68k_register_ref {
	enum m68k_register_kind kind;
	unsigned number;
};

/*
 * The mnemonics of the integer instructions the encoder knows.  The
 * condition-code families (bcc, scc) are not in the table: they are
 * resolved from the condition names.  The param of a row is the base of the
 * operation word, except where the family says otherwise.
 *
 * Values referenced: [M68KPRM] Section 8 (the operation words of each
 * instruction) and the opmode tables of Section 4: ADD 1101, SUB 1001, AND
 * 1100, OR 1000, CMP and EOR 1011, ADDI 0000 0110, SUBI 0000 0100, ANDI
 * 0000 0010, ORI 0000 0000, EORI 0000 1010, CMPI 0000 1100, ADDQ 0101 ddd0,
 * SUBQ 0101 ddd1, ADDX 1101 ddd1 ss00 and SUBX 1001 ddd1 ss00, CLR 0100 0010,
 * NEG 0100 0100, NEGX 0100 0000, NOT 0100 0110, TST 0100 1010, JSR 0100
 * 1110 10, JMP 0100 1110 11, NOP 4E71, RTS 4E75, ILLEGAL 4AFC.
 */
static const struct m68k_mnemonic_row m68k_mnemonics[] = {
	{ "move",    M68K_FAMILY_MOVE,      0,      0 },
	{ "movea",   M68K_FAMILY_MOVEA,     0,      0 },
	{ "moveq",   M68K_FAMILY_MOVEQ,     0,      0 },
	{ "lea",     M68K_FAMILY_LEA,       0,      0 },
	{ "pea",     M68K_FAMILY_PEA,       0,      0 },
	{ "clr",     M68K_FAMILY_UNARY,     0x4200, 0 },
	{ "neg",     M68K_FAMILY_UNARY,     0x4400, 0 },
	{ "negx",    M68K_FAMILY_UNARY,     0x4000, 0 },
	{ "not",     M68K_FAMILY_UNARY,     0x4600, 0 },
	{ "tst",     M68K_FAMILY_TST,       0x4A00, 0 },
	{ "add",     M68K_FAMILY_ARITH,     0xD000, M68K_F_ADDRESS_FORM | M68K_F_AN_SOURCE },
	{ "sub",     M68K_FAMILY_ARITH,     0x9000, M68K_F_ADDRESS_FORM | M68K_F_AN_SOURCE },
	{ "and",     M68K_FAMILY_ARITH,     0xC000, 0 },
	{ "or",      M68K_FAMILY_ARITH,     0x8000, 0 },
	{ "eor",     M68K_FAMILY_EOR,       0xB000, 0 },
	{ "cmp",     M68K_FAMILY_CMP,       0xB000, 0 },
	{ "adda",    M68K_FAMILY_ADDRESS,   0xD000, 0 },
	{ "suba",    M68K_FAMILY_ADDRESS,   0x9000, 0 },
	{ "cmpa",    M68K_FAMILY_ADDRESS,   0xB000, 0 },
	{ "addi",    M68K_FAMILY_IMMEDIATE, 0x0600, 0 },
	{ "subi",    M68K_FAMILY_IMMEDIATE, 0x0400, 0 },
	{ "andi",    M68K_FAMILY_IMMEDIATE, 0x0200, 0 },
	{ "ori",     M68K_FAMILY_IMMEDIATE, 0x0000, 0 },
	{ "eori",    M68K_FAMILY_IMMEDIATE, 0x0A00, 0 },
	{ "cmpi",    M68K_FAMILY_IMMEDIATE, 0x0C00, M68K_F_COMPARE },
	{ "addq",    M68K_FAMILY_QUICK,     0x5000, 0 },
	{ "subq",    M68K_FAMILY_QUICK,     0x5100, 0 },
	{ "addx",    M68K_FAMILY_EXTENDED,  0xD100, 0 },
	{ "subx",    M68K_FAMILY_EXTENDED,  0x9100, 0 },
	{ "muls",    M68K_FAMILY_MULDIV,    0,      M68K_F_MULTIPLY | M68K_F_SIGNED },
	{ "mulu",    M68K_FAMILY_MULDIV,    0,      M68K_F_MULTIPLY },
	{ "divs",    M68K_FAMILY_MULDIV,    0,      M68K_F_SIGNED },
	{ "divu",    M68K_FAMILY_MULDIV,    0,      0 },
	{ "divsl",   M68K_FAMILY_MULDIV,    0,      M68K_F_SIGNED | M68K_F_LONG_ONLY },
	{ "divul",   M68K_FAMILY_MULDIV,    0,      M68K_F_LONG_ONLY },
	{ "asr",     M68K_FAMILY_SHIFT,     0,      0 },
	{ "asl",     M68K_FAMILY_SHIFT,     1,      0 },
	{ "lsr",     M68K_FAMILY_SHIFT,     2,      0 },
	{ "lsl",     M68K_FAMILY_SHIFT,     3,      0 },
	{ "ext",     M68K_FAMILY_EXT,       0,      0 },
	{ "extb",    M68K_FAMILY_EXT,       1,      0 },
	{ "swap",    M68K_FAMILY_SWAP,      0,      0 },
	{ "cas",     M68K_FAMILY_CAS,       0x08C0, 0 },
	{ "jsr",     M68K_FAMILY_JUMP,      0x4E80, 0 },
	{ "jmp",     M68K_FAMILY_JUMP,      0x4EC0, 0 },
	{ "link",    M68K_FAMILY_LINK,      0,      0 },
	{ "unlk",    M68K_FAMILY_UNLK,      0,      0 },
	{ "movem",   M68K_FAMILY_MOVEM,     0,      0 },
	{ "trap",    M68K_FAMILY_TRAP,      0,      0 },
	{ "bra",     M68K_FAMILY_BRANCH,    0,      0 },
	{ "bsr",     M68K_FAMILY_BRANCH,    1,      0 },
	{ "nop",     M68K_FAMILY_NOARG,     0x4E71, 0 },
	{ "rts",     M68K_FAMILY_NOARG,     0x4E75, 0 },
	{ "illegal", M68K_FAMILY_NOARG,     0x4AFC, 0 },
	{ "fmove",   M68K_FAMILY_FMOVE,     0,      0 },
	{ "fmovem",  M68K_FAMILY_FMOVEM,    0,      0 },
	{ "fmovecr", M68K_FAMILY_FMOVECR,   0,      0 },
	{ "fsincos", M68K_FAMILY_FSINCOS,   0x30,   0 },
	{ "ftst",    M68K_FAMILY_FTST,      0x3A,   0 },
	{ "fnop",    M68K_FAMILY_FNOP,      0,      0 },
	{ "fint",    M68K_FAMILY_FARITH,    0x01,   M68K_F_FP_MONADIC },
	{ "fsinh",   M68K_FAMILY_FARITH,    0x02,   M68K_F_FP_MONADIC },
	{ "fintrz",  M68K_FAMILY_FARITH,    0x03,   M68K_F_FP_MONADIC },
	{ "fsqrt",   M68K_FAMILY_FARITH,    0x04,   M68K_F_FP_MONADIC },
	{ "flognp1", M68K_FAMILY_FARITH,    0x06,   M68K_F_FP_MONADIC },
	{ "fetoxm1", M68K_FAMILY_FARITH,    0x08,   M68K_F_FP_MONADIC },
	{ "ftanh",   M68K_FAMILY_FARITH,    0x09,   M68K_F_FP_MONADIC },
	{ "fatan",   M68K_FAMILY_FARITH,    0x0A,   M68K_F_FP_MONADIC },
	{ "fasin",   M68K_FAMILY_FARITH,    0x0C,   M68K_F_FP_MONADIC },
	{ "fatanh",  M68K_FAMILY_FARITH,    0x0D,   M68K_F_FP_MONADIC },
	{ "fsin",    M68K_FAMILY_FARITH,    0x0E,   M68K_F_FP_MONADIC },
	{ "ftan",    M68K_FAMILY_FARITH,    0x0F,   M68K_F_FP_MONADIC },
	{ "fetox",   M68K_FAMILY_FARITH,    0x10,   M68K_F_FP_MONADIC },
	{ "ftwotox", M68K_FAMILY_FARITH,    0x11,   M68K_F_FP_MONADIC },
	{ "ftentox", M68K_FAMILY_FARITH,    0x12,   M68K_F_FP_MONADIC },
	{ "flogn",   M68K_FAMILY_FARITH,    0x14,   M68K_F_FP_MONADIC },
	{ "flog10",  M68K_FAMILY_FARITH,    0x15,   M68K_F_FP_MONADIC },
	{ "flog2",   M68K_FAMILY_FARITH,    0x16,   M68K_F_FP_MONADIC },
	{ "fabs",    M68K_FAMILY_FARITH,    0x18,   M68K_F_FP_MONADIC },
	{ "fcosh",   M68K_FAMILY_FARITH,    0x19,   M68K_F_FP_MONADIC },
	{ "fneg",    M68K_FAMILY_FARITH,    0x1A,   M68K_F_FP_MONADIC },
	{ "facos",   M68K_FAMILY_FARITH,    0x1C,   M68K_F_FP_MONADIC },
	{ "fcos",    M68K_FAMILY_FARITH,    0x1D,   M68K_F_FP_MONADIC },
	{ "fgetexp", M68K_FAMILY_FARITH,    0x1E,   M68K_F_FP_MONADIC },
	{ "fgetman", M68K_FAMILY_FARITH,    0x1F,   M68K_F_FP_MONADIC },
	{ "fdiv",    M68K_FAMILY_FARITH,    0x20,   0 },
	{ "fmod",    M68K_FAMILY_FARITH,    0x21,   0 },
	{ "fadd",    M68K_FAMILY_FARITH,    0x22,   0 },
	{ "fmul",    M68K_FAMILY_FARITH,    0x23,   0 },
	{ "fsgldiv", M68K_FAMILY_FARITH,    0x24,   0 },
	{ "frem",    M68K_FAMILY_FARITH,    0x25,   0 },
	{ "fscale",  M68K_FAMILY_FARITH,    0x26,   0 },
	{ "fsglmul", M68K_FAMILY_FARITH,    0x27,   0 },
	{ "fsub",    M68K_FAMILY_FARITH,    0x28,   0 },
	{ "fcmp",    M68K_FAMILY_FARITH,    0x38,   0 },
	{ "fsmove",  M68K_FAMILY_FARITH,    0x40,   0 },
	{ "fssqrt",  M68K_FAMILY_FARITH,    0x41,   M68K_F_FP_MONADIC },
	{ "fdmove",  M68K_FAMILY_FARITH,    0x44,   0 },
	{ "fdsqrt",  M68K_FAMILY_FARITH,    0x45,   M68K_F_FP_MONADIC },
	{ "fsabs",   M68K_FAMILY_FARITH,    0x58,   M68K_F_FP_MONADIC },
	{ "fsneg",   M68K_FAMILY_FARITH,    0x5A,   M68K_F_FP_MONADIC },
	{ "fdabs",   M68K_FAMILY_FARITH,    0x5C,   M68K_F_FP_MONADIC },
	{ "fdneg",   M68K_FAMILY_FARITH,    0x5E,   M68K_F_FP_MONADIC },
	{ "fsdiv",   M68K_FAMILY_FARITH,    0x60,   0 },
	{ "fsadd",   M68K_FAMILY_FARITH,    0x62,   0 },
	{ "fsmul",   M68K_FAMILY_FARITH,    0x63,   0 },
	{ "fddiv",   M68K_FAMILY_FARITH,    0x64,   0 },
	{ "fdadd",   M68K_FAMILY_FARITH,    0x66,   0 },
	{ "fdmul",   M68K_FAMILY_FARITH,    0x67,   0 },
	{ "fssub",   M68K_FAMILY_FARITH,    0x68,   0 },
	{ "fdsub",   M68K_FAMILY_FARITH,    0x6C,   0 },
	{ NULL,      M68K_FAMILY_NONE,      0,      0 }
};

/*
 * The condition names and their codes, in the order of the condition field
 * ([M68KPRM] Table 3-19); hs and lo are the other names of cc and cs.
 */
static const struct m68k_condition_name m68k_conditions[] = {
	{ "t",  0 },
	{ "f",  1 },
	{ "hi", 2 },
	{ "ls", 3 },
	{ "cc", 4 },
	{ "hs", 4 },
	{ "cs", 5 },
	{ "lo", 5 },
	{ "ne", 6 },
	{ "eq", 7 },
	{ "vc", 8 },
	{ "vs", 9 },
	{ "pl", 10 },
	{ "mi", 11 },
	{ "ge", 12 },
	{ "lt", 13 },
	{ "gt", 14 },
	{ "le", 15 },
	{ NULL, 0 }
};

/*
 * The floating point condition names and their predicates ([M68KPRM] Table 3-23), in the order of the predicate.
 */
static const struct m68k_condition_name m68k_fp_conditions[] = {
	{ "f",    0 },
	{ "eq",   1 },
	{ "ogt",  2 },
	{ "oge",  3 },
	{ "olt",  4 },
	{ "ole",  5 },
	{ "ogl",  6 },
	{ "or",   7 },
	{ "un",   8 },
	{ "ueq",  9 },
	{ "ugt",  10 },
	{ "uge",  11 },
	{ "ult",  12 },
	{ "ule",  13 },
	{ "ne",   14 },
	{ "t",    15 },
	{ "sf",   16 },
	{ "seq",  17 },
	{ "gt",   18 },
	{ "ge",   19 },
	{ "lt",   20 },
	{ "le",   21 },
	{ "gl",   22 },
	{ "gle",  23 },
	{ "ngle", 24 },
	{ "ngl",  25 },
	{ "nle",  26 },
	{ "nlt",  27 },
	{ "nge",  28 },
	{ "ngt",  29 },
	{ "sne",  30 },
	{ "st",   31 },
	{ NULL,   0 }
};

/*
 * Forward declarations of the static functions, in the order they are defined.
 */
static void m68k_put_word(struct m68k_encoded *out, unsigned value);
static void m68k_put_long(struct m68k_encoded *out, uint64_t value);
static void m68k_add_fixup(struct m68k_encoded *out, unsigned offset, unsigned size, int pc_relative, uint32_t type, const struct as_expr *expr, int64_t pc_bias);
static int m68k_is_symbolic(const struct as_expr *expr);
static int m68k_in_range(int64_t value, int64_t minimum, int64_t maximum);
static unsigned m68k_operand_class(const struct m68k_asm_operand *operand);
static int m68k_put_immediate(struct m68k_encoded *out, const struct as_expr *expr, unsigned bytes, const char **message);
static int m68k_put_word_field(struct m68k_encoded *out, const struct as_expr *expr, int pc_relative, int64_t pc_bias, const char **message);
static int m68k_put_long_field(struct m68k_encoded *out, const struct as_expr *expr, int pc_relative, int64_t pc_bias, const char **message);
static int m68k_put_index(struct m68k_encoded *out, const struct m68k_asm_operand *operand, int pc_relative, const char **message);
static int m68k_encode_ea(struct m68k_encoded *out, const struct m68k_asm_operand *operand, unsigned allowed, unsigned imm_bytes, unsigned *field, const char **message);
static int m68k_choose_size(const struct m68k_asm_inst *inst, unsigned allowed, enum m68k_size default_size, unsigned *code, unsigned *bytes, const char **message);
static int m68k_check_count(const struct m68k_asm_inst *inst, unsigned count, const char **message);
static int m68k_encode_move(const struct m68k_asm_inst *inst, struct m68k_encoded *out, const char **message);
static int m68k_encode_movea(const struct m68k_asm_inst *inst, struct m68k_encoded *out, const char **message);
static int m68k_encode_moveq(const struct m68k_asm_inst *inst, struct m68k_encoded *out, const char **message);
static int m68k_encode_address_of(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_unary(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_address_register(const struct m68k_asm_inst *inst, unsigned base, struct m68k_encoded *out, const char **message);
static int m68k_encode_arith(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_eor(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_cmp(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_immediate(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_quick(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_extended(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_muldiv(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_shift(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_ext(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_swap(const struct m68k_asm_inst *inst, struct m68k_encoded *out, const char **message);
static int m68k_encode_cas(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static unsigned m68k_operand_limit(const char *mnemonic);
static int m68k_encode_scc(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_branch(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_jump(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_link(const struct m68k_asm_inst *inst, struct m68k_encoded *out, const char **message);
static int m68k_encode_unlk(const struct m68k_asm_inst *inst, struct m68k_encoded *out, const char **message);
static int m68k_register_mask(const struct m68k_asm_operand *operand, uint32_t *mask);
static int m68k_encode_movem(const struct m68k_asm_inst *inst, struct m68k_encoded *out, const char **message);
static int m68k_encode_trap(const struct m68k_asm_inst *inst, struct m68k_encoded *out, const char **message);
static int m68k_encode_noarg(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_put_fp_immediate(struct m68k_encoded *out, const struct as_expr *expr, enum m68k_size size, const char **message);
static int m68k_encode_fp_ea(struct m68k_encoded *out, const struct m68k_asm_operand *operand, unsigned allowed, enum m68k_size size, unsigned *field, const char **message);
static int m68k_fp_choose_size(const struct m68k_asm_inst *inst, enum m68k_size *size, unsigned *code, const char **message);
static int m68k_check_fp_register(const struct m68k_asm_operand *operand, const char **message);
static int m68k_encode_fp_source(const struct m68k_asm_inst *inst, const struct m68k_asm_operand *source, unsigned tail, struct m68k_encoded *out, const char **message);
static int m68k_encode_farith(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_ftst(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_fsincos(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_fmovecr(const struct m68k_asm_inst *inst, struct m68k_encoded *out, const char **message);
static unsigned m68k_control_select(const struct m68k_asm_operand *operand);
static int m68k_encode_control_move(const struct m68k_asm_inst *inst, unsigned select, const struct m68k_asm_operand *target, int store, struct m68k_encoded *out, const char **message);
static int m68k_encode_fmove(const struct m68k_asm_inst *inst, struct m68k_encoded *out, const char **message);
static int m68k_fmovem_is_list(const struct m68k_asm_operand *operand);
static int m68k_encode_fmovem(const struct m68k_asm_inst *inst, struct m68k_encoded *out, const char **message);
static int m68k_encode_fbranch(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_fscc(const struct m68k_asm_inst *inst, const struct m68k_form *form, struct m68k_encoded *out, const char **message);
static int m68k_encode_fnop(const struct m68k_asm_inst *inst, struct m68k_encoded *out, const char **message);
static int m68k_fold_mnemonic(const char *mnemonic, char *name, size_t size);
static int m68k_condition_lookup(const struct m68k_condition_name *table, const char *name, unsigned *code);
static int m68k_find_form(const char *name, struct m68k_form *form);
static int m68k_split_mnemonic(const char *text, char *name, size_t capacity, enum m68k_size *size);
static int m68k_lookup_register(const char *text, size_t length, struct m68k_register_ref *reference);
static int m68k_try_register(struct as_lexer *lex, struct m68k_register_ref *reference);
static int m68k_parse_reglist(struct as_ctx *ctx, struct as_lexer *lex, const struct m68k_register_ref *first, struct m68k_asm_operand *operand);
static int m68k_parse_register_operand(struct as_ctx *ctx, struct as_lexer *lex, const struct m68k_register_ref *reference, struct m68k_asm_operand *operand);
static int m68k_parse_index(struct as_ctx *ctx, struct as_lexer *lex, struct m68k_asm_operand *operand);
static int m68k_parse_base_tail(struct as_ctx *ctx, struct as_lexer *lex, struct m68k_asm_operand *operand);
static int m68k_parse_parenthesis(struct as_ctx *ctx, struct as_lexer *lex, struct m68k_asm_operand *operand);
static int m68k_parse_expression_operand(struct as_ctx *ctx, struct as_lexer *lex, struct m68k_asm_operand *operand);
static int m68k_text_append(char *text, size_t size, size_t *used, const char *piece);
static int m68k_format_number(char *text, size_t size, size_t *used, int64_t value);
static int64_t m68k_wrap_signed(int64_t value, unsigned bytes);
static int m68k_format_expression(char *text, size_t size, size_t *used, const struct as_expr *expr, unsigned wrap);
static int m68k_format_register(char *text, size_t size, size_t *used, enum m68k_register_kind kind, unsigned number);
static int m68k_format_index(char *text, size_t size, size_t *used, const struct m68k_asm_operand *operand);
static int m68k_format_reglist(char *text, size_t size, size_t *used, uint32_t mask);
static int m68k_format_raw_bits(char *text, size_t size, size_t *used, int64_t value, unsigned raw_bytes);
static int m68k_format_operand(const struct m68k_asm_operand *operand, unsigned wrap, unsigned raw_bytes, char *text, size_t size, size_t *used);
static unsigned m68k_fp_raw_bytes(enum m68k_size size);
static int m68k_format_control_operand(const struct m68k_asm_operand *operand);
static void m68k_format_size(const struct m68k_asm_inst *inst, const char **suffix, unsigned *bytes, unsigned *raw_bytes);
static void m68k_size_text(enum m68k_size size, const char **suffix, unsigned *bytes);

/*
 * The assembler part of m68k.
 *
 * The comment character is '|' (a '#' is an immediate).
 */
static int m68k_as_is_tls_reloc(uint32_t type);

const struct as_target_ops m68k_as_target_ops = {
	&zc_target_m68k,
	"|",
	m68k_as_instruction,
	m68k_as_apply_fixup,
	m68k_as_modifier,
	m68k_as_directive,
	m68k_as_data_reloc,
	m68k_as_fill_code,
	0,
	NULL,
	m68k_as_is_tls_reloc
};

/* Tells whether an m68k relocation type requires its target symbol to have type STT_TLS. */
static int
m68k_as_is_tls_reloc(
	uint32_t type)
{
	/* TLS relocations on m68k. */
	switch (type) {
	case ZC_R_68K_TLS_GD32:
	case ZC_R_68K_TLS_GD16:
	case ZC_R_68K_TLS_GD8:
	case ZC_R_68K_TLS_LDM32:
	case ZC_R_68K_TLS_LDM16:
	case ZC_R_68K_TLS_LDM8:
	case ZC_R_68K_TLS_LDO32:
	case ZC_R_68K_TLS_LDO16:
	case ZC_R_68K_TLS_LDO8:
	case ZC_R_68K_TLS_IE32:
	case ZC_R_68K_TLS_IE16:
	case ZC_R_68K_TLS_IE8:
	case ZC_R_68K_TLS_LE32:
	case ZC_R_68K_TLS_LE16:
	case ZC_R_68K_TLS_LE8:
	case ZC_R_68K_TLS_DTPMOD32:
	case ZC_R_68K_TLS_DTPREL32:
	case ZC_R_68K_TLS_TPREL32:
		return 1;
	default:
		return 0;
	}
}

/*
 * Encodes one parsed instruction.
 *
 * Returns 0 with the words and the fields left to fix up, or -1 with message set when no form of the
 * mnemonic takes the operands.  The mnemonic is read without regard to case.
 */
int
m68k_encode(
	const struct m68k_asm_inst *inst,
	struct m68k_encoded *out,
	const char **message)
{
	struct m68k_form form;
	char name[M68K_MNEMONIC_SIZE];
	const char *error;
	int status;
	int found;

	/* Starts from an instruction with no words and no fixups. */
	memset(out, 0, sizeof(*out));
	error = "invalid operands";
	*message = error;

	/* Folds the mnemonic to lower case. */
	status = m68k_fold_mnemonic(inst->mnemonic, name, sizeof(name));
	if (status != 0) {
		*message = "unknown instruction";
		return -1;
	}

	/* Looks the mnemonic up. */
	found = m68k_find_form(name, &form);
	if (!found) {
		*message = "unknown instruction";
		return -1;
	}

	/* Each family has its own encoder. */
	status = -1;
	switch (form.family) {
	case M68K_FAMILY_MOVE:
		status = m68k_encode_move(inst, out, &error);
		break;

	case M68K_FAMILY_MOVEA:
		status = m68k_encode_movea(inst, out, &error);
		break;

	case M68K_FAMILY_MOVEQ:
		status = m68k_encode_moveq(inst, out, &error);
		break;

	case M68K_FAMILY_LEA:
	case M68K_FAMILY_PEA:
		status = m68k_encode_address_of(inst, &form, out, &error);
		break;

	case M68K_FAMILY_UNARY:
	case M68K_FAMILY_TST:
		status = m68k_encode_unary(inst, &form, out, &error);
		break;

	case M68K_FAMILY_ARITH:
		status = m68k_encode_arith(inst, &form, out, &error);
		break;

	case M68K_FAMILY_EOR:
		status = m68k_encode_eor(inst, &form, out, &error);
		break;

	case M68K_FAMILY_CMP:
		status = m68k_encode_cmp(inst, &form, out, &error);
		break;

	case M68K_FAMILY_ADDRESS:
		status = m68k_encode_address_register(inst, form.param, out, &error);
		break;

	case M68K_FAMILY_IMMEDIATE:
		status = m68k_encode_immediate(inst, &form, out, &error);
		break;

	case M68K_FAMILY_QUICK:
		status = m68k_encode_quick(inst, &form, out, &error);
		break;

	case M68K_FAMILY_EXTENDED:
		status = m68k_encode_extended(inst, &form, out, &error);
		break;

	case M68K_FAMILY_MULDIV:
		status = m68k_encode_muldiv(inst, &form, out, &error);
		break;

	case M68K_FAMILY_SHIFT:
		status = m68k_encode_shift(inst, &form, out, &error);
		break;

	case M68K_FAMILY_EXT:
		status = m68k_encode_ext(inst, &form, out, &error);
		break;

	case M68K_FAMILY_SWAP:
		status = m68k_encode_swap(inst, out, &error);
		break;

	case M68K_FAMILY_CAS:
		status = m68k_encode_cas(inst, &form, out, &error);
		break;

	case M68K_FAMILY_SCC:
		status = m68k_encode_scc(inst, &form, out, &error);
		break;

	case M68K_FAMILY_BRANCH:
		status = m68k_encode_branch(inst, &form, out, &error);
		break;

	case M68K_FAMILY_JUMP:
		status = m68k_encode_jump(inst, &form, out, &error);
		break;

	case M68K_FAMILY_LINK:
		status = m68k_encode_link(inst, out, &error);
		break;

	case M68K_FAMILY_UNLK:
		status = m68k_encode_unlk(inst, out, &error);
		break;

	case M68K_FAMILY_MOVEM:
		status = m68k_encode_movem(inst, out, &error);
		break;

	case M68K_FAMILY_TRAP:
		status = m68k_encode_trap(inst, out, &error);
		break;

	case M68K_FAMILY_NOARG:
		status = m68k_encode_noarg(inst, &form, out, &error);
		break;

	case M68K_FAMILY_FARITH:
		status = m68k_encode_farith(inst, &form, out, &error);
		break;

	case M68K_FAMILY_FTST:
		status = m68k_encode_ftst(inst, &form, out, &error);
		break;

	case M68K_FAMILY_FMOVE:
		status = m68k_encode_fmove(inst, out, &error);
		break;

	case M68K_FAMILY_FMOVECR:
		status = m68k_encode_fmovecr(inst, out, &error);
		break;

	case M68K_FAMILY_FSINCOS:
		status = m68k_encode_fsincos(inst, &form, out, &error);
		break;

	case M68K_FAMILY_FMOVEM:
		status = m68k_encode_fmovem(inst, out, &error);
		break;

	case M68K_FAMILY_FBRANCH:
		status = m68k_encode_fbranch(inst, &form, out, &error);
		break;

	case M68K_FAMILY_FSCC:
		status = m68k_encode_fscc(inst, &form, out, &error);
		break;

	case M68K_FAMILY_FNOP:
		status = m68k_encode_fnop(inst, out, &error);
		break;

	default:
		break;
	}

	/* A refusal leaves no half-written words behind. */
	if (status != 0) {
		memset(out, 0, sizeof(*out));
		*message = error;
		return -1;
	}

	/* Succeeded: the words and fixups are complete. */
	return 0;
}

/*
 * Parses one operand: a register, a register pair or list, #immediate, memory, or an address or target expression.
 *
 * The forms are %d0, %a0, %sp, %fp (the address register a6), %fp0, %fpcr, %d1:%d0, %d0-%d3/%a2, #expr, (%a0), (%a0)+,
 * -(%sp), expr(%a0), (expr,%a0), expr(%a0,%d1.l*4), (expr,%a0,%d1.l*4), expr(%pc), (expr,%pc,%d1.w), expr, expr:w and
 * expr:l.  A register is always written with its %; a bare name is a symbol (so a C object named a0 or sp is an
 * address).  A bare expression is an absolute long address (a branch takes it as its target).  Returns 0, or -1 after a diagnostic.
 */
int
m68k_parse_operand(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct m68k_asm_operand *operand)
{
	struct m68k_register_ref reference;
	struct m68k_register_ref base;
	struct as_lexer saved;
	struct as_token token;
	int found;
	int accepted;
	int status;

	/* Starts from an empty operand. */
	memset(operand, 0, sizeof(*operand));
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return -1;

	/* An immediate value begins with '#'. */
	if (token.kind == AS_TOK_PUNCT && token.punct == '#') {
		as_lex_next(lex, &token);
		status = as_parse_expr(ctx, lex, &operand->expr);
		if (status != 0)
			return -1;
		operand->kind = M68K_OPD_IMM;
		return 0;
	}

	/* A register, a register pair or a register list. */
	found = m68k_try_register(lex, &reference);
	if (found) {
		status = m68k_parse_register_operand(ctx, lex, &reference, operand);
		if (status != 0)
			return -1;
		return 0;
	}
	if (token.kind == AS_TOK_PUNCT && token.punct == '%') {
		zc_error(as_diag(ctx), as_location(ctx), "unknown register");
		return -1;
	}

	/* -(An) is the predecrement mode; any other '-' begins an expression. */
	if (token.kind == AS_TOK_PUNCT && token.punct == '-') {
		saved = *lex;
		as_lex_next(lex, &token);
		accepted = as_lex_accept(lex, '(');
		if (accepted) {
			found = m68k_try_register(lex, &base);
			if (found && base.kind == M68K_RK_ADDRESS) {
				accepted = as_lex_accept(lex, ')');
				if (accepted) {
					operand->kind = M68K_OPD_PREDEC;
					operand->number = base.number;
					return 0;
				}
			}
		}
		*lex = saved;
	}

	/* A parenthesis begins a register indirect mode, a (displacement,register) mode, or a parenthesized expression. */
	if (token.kind == AS_TOK_PUNCT && token.punct == '(') {
		status = m68k_parse_parenthesis(ctx, lex, operand);
		if (status != 0)
			return -1;
		return 0;
	}

	/* An expression: an address, a displacement before '(', or a branch target. */
	status = m68k_parse_expression_operand(ctx, lex, operand);
	if (status != 0)
		return -1;

	/* Succeeded: the operand is parsed. */
	return 0;
}

/*
 * Writes the canonical text of an instruction: the mnemonic with its size suffix, a tab, then the operands separated by ", ".
 *
 * The suffix follows the instruction (none for moveq, swap, lea, pea, unlk, jsr, jmp, rts, nop, illegal, trap and the
 * condition sets and fnop; always .s, .w or .l for a branch), an immediate value is written as a signed number of the
 * operand size, a branch target is written .+N or .-N (the distance from the start of the instruction), and an
 * expression that holds a symbol is written sym<id> with +N or -N.  A floating point instruction always has its data
 * format written (.x when none is given, .l for a control register move), a single or double precision immediate is
 * written as 0x and the bits of the value, and a list of control registers follows the data registers.  Returns 0, or
 * -1 when size is too small.
 */
int
m68k_format_inst(
	const struct m68k_asm_inst *inst,
	char *text,
	size_t size)
{
	const char *suffix;
	unsigned bytes;
	unsigned raw_bytes;
	size_t used;
	unsigned index;
	int status;

	/* Starts with an empty text. */
	if (size == 0)
		return -1;
	text[0] = '\0';
	used = 0;

	/* The mnemonic and its size suffix. */
	m68k_format_size(inst, &suffix, &bytes, &raw_bytes);
	status = m68k_text_append(text, size, &used, inst->mnemonic);
	if (status != 0)
		return -1;
	status = m68k_text_append(text, size, &used, suffix);
	if (status != 0)
		return -1;

	/* A tab, then the operands separated by a comma and a space. */
	for (index = 0;
	     index < inst->operand_count;
	     index++) {
		if (index == 0)
			status = m68k_text_append(text, size, &used, "\t");
		else
			status = m68k_text_append(text, size, &used, ", ");
		if (status != 0)
			return -1;
		status = m68k_format_operand(&inst->op[index], bytes, raw_bytes, text, size, &used);
		if (status != 0)
			return -1;
	}

	/* Succeeded: the text is complete. */
	return 0;
}

/*
 * Assembles one instruction line: parses the operands, encodes them and gives the words and fixups to the assembler.
 *
 * The mnemonic carries its size suffix (move.l, bra.s); the suffix is cut off here.  Returns 0, or -1 after a diagnostic.
 */
int
m68k_as_instruction(
	struct as_ctx *ctx,
	const char *mnemonic,
	struct as_lexer *lex)
{
	struct m68k_asm_inst inst;
	struct m68k_encoded encoded;
	struct as_fixup fixup;
	char name[M68K_MNEMONIC_SIZE];
	unsigned char bytes[M68K_MAX_WORDS * 2];
	const char *message;
	uint64_t start;
	unsigned index;
	int at_end;
	int accepted;
	int status;

	/* Starts from an instruction with no operands, and takes the size suffix off the mnemonic. */
	memset(&inst, 0, sizeof(inst));
	status = m68k_split_mnemonic(mnemonic, name, sizeof(name), &inst.size);
	if (status != 0) {
		zc_error(as_diag(ctx), as_location(ctx), "unknown instruction '%s'", mnemonic);
		return -1;
	}
	inst.mnemonic = name;

	/* Reads the operands, separated by commas. */
	at_end = as_lex_at_end(lex);
	while (!at_end) {
		if (inst.operand_count == m68k_operand_limit(name)) {
			zc_error(as_diag(ctx), as_location(ctx), "too many operands for '%s'", mnemonic);
			return -1;
		}
		status = m68k_parse_operand(ctx, lex, &inst.op[inst.operand_count]);
		if (status != 0)
			return -1;
		inst.operand_count++;
		accepted = as_lex_accept(lex, ',');
		if (!accepted)
			break;
	}

	/* Nothing may follow the operands. */
	at_end = as_lex_at_end(lex);
	if (!at_end) {
		zc_error(as_diag(ctx), as_location(ctx), "unexpected text after the operands of '%s'", mnemonic);
		return -1;
	}

	/* Encodes the instruction. */
	status = m68k_encode(&inst, &encoded, &message);
	if (status != 0) {
		zc_error(as_diag(ctx), as_location(ctx), "%s: '%s'", message, mnemonic);
		return -1;
	}

	/* Appends the words to the current section, big endian. */
	for (index = 0;
	     index < encoded.word_count;
	     index++) {
		bytes[index * 2] = (unsigned char)(encoded.words[index] >> 8);
		bytes[index * 2 + 1] = (unsigned char)(encoded.words[index] & 0xFF);
	}
	start = as_offset(ctx);
	as_emit_bytes(ctx, bytes, encoded.word_count * 2U);

	/* Registers the fields that hold symbols; a PC-relative field counts from its program counter. */
	for (index = 0;
	     index < encoded.fixup_count;
	     index++) {
		memset(&fixup, 0, sizeof(fixup));
		fixup.offset = start + encoded.fixups[index].offset;
		fixup.reloc_type = encoded.fixups[index].reloc_type;
		fixup.expr = encoded.fixups[index].expr;
		fixup.pc_relative = encoded.fixups[index].pc_relative;
		fixup.size = encoded.fixups[index].size;
		if (fixup.pc_relative)
			fixup.expr.value += encoded.fixups[index].pc_bias;
		as_add_fixup(ctx, &fixup);
	}

	/* Succeeded: the instruction is in the section. */
	return 0;
}

/*
 * Patches a fixup that resolved inside the object, or checks the range of a constant: 0 when written, -1 after a diagnostic.
 *
 * Values referenced: the field sizes of the types in lib/zc_elf.h: R_68K_32 and PC32 are 4 bytes, 16 and PC16 are 2
 * bytes, 8 and PC8 are 1 byte.  The 8-bit displacement of a branch is never 0 or -1, which mark the longer forms.
 */
int
m68k_as_apply_fixup(
	struct as_ctx *ctx,
	const struct as_fixup *fixup,
	unsigned char *place,
	int64_t value)
{
	int64_t minimum;
	int64_t maximum;
	unsigned size;
	unsigned shift;
	unsigned index;

	/* Takes the size and the range of values of each type that can be written here. */
	switch (fixup->reloc_type) {
	case ZC_R_68K_32:
		size = 4;
		minimum = -2147483647 - 1;
		maximum = M68K_UINT32_MAX;
		break;

	case ZC_R_68K_16:
		size = 2;
		minimum = -32768;
		maximum = 65535;
		break;

	case ZC_R_68K_8:
		size = 1;
		minimum = -128;
		maximum = 255;
		break;

	case ZC_R_68K_PC32:
		size = 4;
		minimum = -2147483647 - 1;
		maximum = 2147483647;
		break;

	case ZC_R_68K_PC16:
		size = 2;
		minimum = -32768;
		maximum = 32767;
		break;

	case ZC_R_68K_PC8:
		size = 1;
		minimum = -128;
		maximum = 127;
		break;

	case ZC_R_68K_TLS_LE32:
		/* The linker computes the offset from the thread pointer, so it stays a relocation. */
		return 1;

	default:
		zc_error(as_diag(ctx), as_location(ctx), "relocation type %u cannot be resolved by the assembler", (unsigned)fixup->reloc_type);
		return -1;
	}

	/* The field must be the size the type writes. */
	if (fixup->size != size) {
		zc_error(as_diag(ctx), as_location(ctx), "relocation type %u does not fit a field of %u bytes", (unsigned)fixup->reloc_type, fixup->size);
		return -1;
	}

	/* Refuses a value the field cannot hold. */
	if (value < minimum || value > maximum) {
		zc_error(as_diag(ctx), as_location(ctx), "value %ld does not fit in %u bytes", (long)value, size);
		return -1;
	}

	/* A branch's 8-bit displacement cannot be 0 or -1: the hardware reads those as the markers of the 16-bit and 32-bit forms. */
	if (fixup->reloc_type == ZC_R_68K_PC8 && (fixup->flags & AS_FIXUP_DATA) == 0) {
		if (value == 0 || value == -1) {
			zc_error(as_diag(ctx), as_location(ctx), "a short branch cannot have a displacement of %ld", (long)value);
			return -1;
		}
	}

	/* Writes the value, most significant byte first. */
	for (index = 0;
	     index < size;
	     index++) {
		shift = (size - 1U - index) * 8U;
		place[index] = (unsigned char)(((uint64_t)value >> shift) & 0xFFU);
	}

	/* Succeeded: the field is written. */
	return 0;
}

/*
 * Maps the name written after '@' to a modifier, 0 when unknown.
 *
 * Values referenced: the name of the thread-local local-exec expression of the m68k assembler of GNU binutils
 * 2.46.1 (x@TLSLE); the same assembler refuses x@TPOFF, so that is no name here either.  The name is compared
 * without regard to case.
 */
unsigned
m68k_as_modifier(
	const char *name)
{
	char folded[M68K_MNEMONIC_SIZE];
	int status;
	int different;

	/* Folds the name to lower case; a name too long for the buffer is no modifier. */
	status = m68k_fold_mnemonic(name, folded, sizeof(folded));
	if (status != 0)
		return 0;

	/* The one modifier of this target. */
	different = strcmp(folded, "tlsle");
	if (different == 0)
		return M68K_MOD_TLSLE;

	/* 0 means the name is unknown. */
	return 0;
}

/*
 * Handles the directives of this target: .even, which pads the current section with a zero byte to a
 * multiple of two (the padding is zero in code too: a no-op word would not fit one byte).  Every other
 * directive is the core's.
 */
int
m68k_as_directive(
	struct as_ctx *ctx,
	const char *name,
	struct as_lexer *lex)
{
	struct zc_obj_section *section;
	unsigned char zero;
	int different;

	/* The statement takes no operand; the core reports any that is left. */
	ZC_UNUSED_PARAMETER(lex);

	/* Any other name is not a directive of this target. */
	different = strcmp(name, "even");
	if (different != 0)
		return 0;

	/* The section as a whole must be at least as aligned as the padding. */
	section = zc_obj_section_at(ctx->obj, ctx->current);
	if (section->align < 2)
		section->align = 2;

	/* An odd offset takes one zero byte to reach the next even one. */
	if ((as_offset(ctx) & 1U) != 0) {
		zero = 0;
		as_emit_bytes(ctx, &zero, 1);
	}

	/* 1 means the statement was handled. */
	return 1;
}

/*
 * Returns the relocation of a data directive of size bytes, 0 when none exists.
 *
 * Values referenced: the types of lib/zc_elf.h: R_68K_32, 16 and 8 for a value, PC32, PC16 and PC8 for a
 * difference from the place.
 */
uint32_t
m68k_as_data_reloc(
	unsigned size,
	int pc_relative,
	unsigned modifier)
{
	/* This target has no modifier. */
	if (modifier != 0)
		return 0;

	/* A PC-relative data value. */
	if (pc_relative) {
		if (size == 4)
			return ZC_R_68K_PC32;
		if (size == 2)
			return ZC_R_68K_PC16;
		if (size == 1)
			return ZC_R_68K_PC8;
		return 0;
	}

	/* An absolute data value. */
	if (size == 4)
		return ZC_R_68K_32;
	if (size == 2)
		return ZC_R_68K_16;
	if (size == 1)
		return ZC_R_68K_8;

	/* Any other size has no relocation. */
	return 0;
}

/*
 * Fills code padding with the nop word 0x4E71, big endian: 0, or -1 when size is odd.
 */
int
m68k_as_fill_code(
	unsigned char *out,
	size_t size)
{
	size_t offset;

	/* Whole words only. */
	if ((size % 2) != 0)
		return -1;

	/* Writes one nop word after another. */
	for (offset = 0;
	     offset < size;
	     offset += 2) {
		out[offset] = (unsigned char)(M68K_NOP_WORD >> 8);
		out[offset + 1] = (unsigned char)(M68K_NOP_WORD & 0xFFU);
	}

	/* Succeeded: the padding is filled. */
	return 0;
}
/*
 * Appends one 16-bit word to an instruction.
 */
static void
m68k_put_word(
	struct m68k_encoded *out,
	unsigned value)
{
	/* An instruction of this encoder never has more words than the array holds. */
	if (out->word_count >= M68K_MAX_WORDS)
		zc_internal_error(__FILE__, __LINE__, "more words than an instruction can have");

	/* Stores the low 16 bits of the value. */
	out->words[out->word_count] = (uint16_t)(value & 0xFFFFU);
	out->word_count++;
}

/*
 * Appends a 32-bit value as two words, the high word first.
 */
static void
m68k_put_long(
	struct m68k_encoded *out,
	uint64_t value)
{
	/* The high word comes first because the machine is big endian. */
	m68k_put_word(out, (unsigned)((value >> 16) & 0xFFFFU));
	m68k_put_word(out, (unsigned)(value & 0xFFFFU));
}

/*
 * Records a field the assembler must fill in later.
 */
static void
m68k_add_fixup(
	struct m68k_encoded *out,
	unsigned offset,
	unsigned size,
	int pc_relative,
	uint32_t type,
	const struct as_expr *expr,
	int64_t pc_bias)
{
	struct m68k_enc_fixup *fixup;

	/* An instruction of this encoder has at most two fields that hold symbols. */
	if (out->fixup_count >= M68K_MAX_FIXUPS)
		zc_internal_error(__FILE__, __LINE__, "more than two fixups in one instruction");

	/* Fills the next fixup. */
	fixup = &out->fixups[out->fixup_count];
	out->fixup_count++;
	fixup->offset = offset;
	fixup->size = size;
	fixup->pc_relative = pc_relative;
	fixup->reloc_type = type;
	fixup->expr = *expr;
	fixup->pc_bias = pc_bias;
}

/*
 * Tells whether an expression holds a symbol, so that its value is known only later.
 */
static int
m68k_is_symbolic(
	const struct as_expr *expr)
{
	/* A symbol, or a symbol subtracted, makes the value known later. */
	if (expr->symbol != 0)
		return 1;
	if (expr->minus_symbol != 0)
		return 1;

	/* Only a number is left. */
	return 0;
}

/*
 * Tells whether a number lies in a closed range.
 */
static int
m68k_in_range(
	int64_t value,
	int64_t minimum,
	int64_t maximum)
{
	/* Below the range. */
	if (value < minimum)
		return 0;

	/* Above the range. */
	if (value > maximum)
		return 0;

	/* Inside the range. */
	return 1;
}

/*
 * Returns the effective address class bit of an operand, 0 when the operand is no effective address.
 */
static unsigned
m68k_operand_class(
	const struct m68k_asm_operand *operand)
{
	/* Each operand kind that names a place or a value has one bit. */
	switch (operand->kind) {
	case M68K_OPD_DREG:
		return M68K_EA_DREG;

	case M68K_OPD_AREG:
		return M68K_EA_AREG;

	case M68K_OPD_IND:
		return M68K_EA_IND;

	case M68K_OPD_POSTINC:
		return M68K_EA_POSTINC;

	case M68K_OPD_PREDEC:
		return M68K_EA_PREDEC;

	case M68K_OPD_DISP:
		return M68K_EA_DISP;

	case M68K_OPD_INDEX:
		return M68K_EA_INDEX;

	case M68K_OPD_ABS_W:
		return M68K_EA_ABS_W;

	case M68K_OPD_ABS_L:
	case M68K_OPD_TARGET:
		return M68K_EA_ABS_L;

	case M68K_OPD_PC_DISP:
		return M68K_EA_PC_DISP;

	case M68K_OPD_PC_INDEX:
		return M68K_EA_PC_INDEX;

	case M68K_OPD_IMM:
		return M68K_EA_IMM;

	default:
		break;
	}

	/* Registers of the floating point unit, lists and pairs are not effective addresses. */
	return 0;
}

/*
 * Appends an immediate value of 1, 2 or 4 bytes: 0, or -1 with message set.
 *
 * A byte is the low byte of a word whose high byte is 0 ([M68KPRM] the
 * immediate field of CMPI).  A symbol is written as zeros with a fixup, for
 * the two sizes that have a relocation.
 */
static int
m68k_put_immediate(
	struct m68k_encoded *out,
	const struct as_expr *expr,
	unsigned bytes,
	const char **message)
{
	int symbolic;

	/* The thread-pointer offset of a symbol fills a whole long word; no other modifier has a meaning here. */
	if (expr->modifier == M68K_MOD_TLSLE) {
		symbolic = m68k_is_symbolic(expr);
		if (!symbolic || bytes != 4) {
			*message = "@TLSLE needs a symbol in a long word immediate";
			return -1;
		}
		m68k_add_fixup(out, out->word_count * 2U, 4, 0, M68K_RELOC_TLS_LE32, expr, 0);
		m68k_put_long(out, 0);
		return 0;
	}
	if (expr->modifier != 0) {
		*message = "relocation modifier not allowed";
		return -1;
	}

	/* A symbol leaves the field zero and asks for a relocation. */
	symbolic = m68k_is_symbolic(expr);
	if (symbolic) {
		if (bytes == 1) {
			*message = "a byte immediate cannot hold a symbol";
			return -1;
		}
		if (bytes == 2) {
			m68k_add_fixup(out, out->word_count * 2U, 2, 0, M68K_RELOC_16, expr, 0);
			m68k_put_word(out, 0);
			return 0;
		}
		m68k_add_fixup(out, out->word_count * 2U, 4, 0, M68K_RELOC_32, expr, 0);
		m68k_put_long(out, 0);
		return 0;
	}

	/* A number must fit the size as a signed or an unsigned value. */
	if (bytes == 1) {
		if (!m68k_in_range(expr->value, -128, 255)) {
			*message = "immediate value out of range for a byte";
			return -1;
		}
		m68k_put_word(out, (unsigned)(expr->value & 0xFF));
		return 0;
	}
	if (bytes == 2) {
		if (!m68k_in_range(expr->value, -32768, 65535)) {
			*message = "immediate value out of range for a word";
			return -1;
		}
		m68k_put_word(out, (unsigned)(expr->value & 0xFFFF));
		return 0;
	}
	if (!m68k_in_range(expr->value, -2147483647 - 1, M68K_UINT32_MAX)) {
		*message = "immediate value out of range for a long word";
		return -1;
	}
	m68k_put_long(out, (uint64_t)expr->value);

	/* Succeeded: the immediate is written. */
	return 0;
}

/*
 * Appends a 16-bit displacement or address word, with a fixup when it holds a symbol: 0, or -1 with message set.
 *
 * A PC-relative field with a number in it is the displacement itself.
 * pc_bias is the distance from the program counter to the field.
 */
static int
m68k_put_word_field(
	struct m68k_encoded *out,
	const struct as_expr *expr,
	int pc_relative,
	int64_t pc_bias,
	const char **message)
{
	uint32_t type;
	int symbolic;

	/* A relocation modifier has no meaning on this target. */
	if (expr->modifier != 0) {
		*message = "relocation modifier not allowed";
		return -1;
	}

	/* A symbol leaves the field zero and asks for a relocation. */
	symbolic = m68k_is_symbolic(expr);
	if (symbolic) {
		type = M68K_RELOC_16;
		if (pc_relative)
			type = M68K_RELOC_PC16;
		m68k_add_fixup(out, out->word_count * 2U, 2, pc_relative, type, expr, pc_bias);
		m68k_put_word(out, 0);
		return 0;
	}

	/* A number is a signed 16-bit value: the hardware sign-extends it. */
	if (!m68k_in_range(expr->value, -32768, 32767)) {
		*message = "displacement or address does not fit in 16 bits";
		return -1;
	}
	m68k_put_word(out, (unsigned)(expr->value & 0xFFFF));

	/* Succeeded: the field is written. */
	return 0;
}

/*
 * Appends a 32-bit address word pair, with a fixup when it holds a symbol: 0, or -1 with message set.
 */
static int
m68k_put_long_field(
	struct m68k_encoded *out,
	const struct as_expr *expr,
	int pc_relative,
	int64_t pc_bias,
	const char **message)
{
	uint32_t type;
	int symbolic;

	/* A relocation modifier has no meaning on this target. */
	if (expr->modifier != 0) {
		*message = "relocation modifier not allowed";
		return -1;
	}

	/* A symbol leaves the field zero and asks for a relocation. */
	symbolic = m68k_is_symbolic(expr);
	if (symbolic) {
		type = M68K_RELOC_32;
		if (pc_relative)
			type = M68K_RELOC_PC32;
		m68k_add_fixup(out, out->word_count * 2U, 4, pc_relative, type, expr, pc_bias);
		m68k_put_long(out, 0);
		return 0;
	}

	/* A number must fit 32 bits as a signed or an unsigned value. */
	if (!m68k_in_range(expr->value, -2147483647 - 1, M68K_UINT32_MAX)) {
		*message = "address or displacement does not fit in 32 bits";
		return -1;
	}
	m68k_put_long(out, (uint64_t)expr->value);

	/* Succeeded: the field is written. */
	return 0;
}

/*
 * Appends the extension words of an indexed operand: 0, or -1 with message set.
 *
 * Values referenced: [M68KPRM] Section 2, Figure 2-2 and Table 2-1: the brief word is D/A, register,
 * W/L, scale, 0, an 8-bit displacement; the full word is D/A, register, W/L, scale, 1, BS 0, IS 0,
 * BD SIZE (10 word, 11 long), 0, I/IS 000, followed by the base displacement.
 */
static int
m68k_put_index(
	struct m68k_encoded *out,
	const struct m68k_asm_operand *operand,
	int pc_relative,
	const char **message)
{
	unsigned word;
	unsigned scale_code;
	unsigned extension_offset;
	int64_t pc_bias;
	int symbolic;
	int status;

	/* Checks the index register, its size and its scale. */
	if (operand->index_reg > 15) {
		*message = "bad index register";
		return -1;
	}
	if (operand->index_size != 2 && operand->index_size != 4) {
		*message = "the index size must be .w or .l";
		return -1;
	}
	scale_code = 0;
	if (operand->scale == 1)
		scale_code = 0;
	else if (operand->scale == 2)
		scale_code = 1;
	else if (operand->scale == 4)
		scale_code = 2;
	else if (operand->scale == 8)
		scale_code = 3;
	else {
		*message = "the scale must be 1, 2, 4 or 8";
		return -1;
	}
	if (operand->expr.modifier != 0) {
		*message = "relocation modifier not allowed";
		return -1;
	}

	/* The upper half of both extension words: the index register, its size and its scale. */
	word = 0;
	if (operand->index_reg >= 8)
		word |= 0x8000U;
	word |= (operand->index_reg & 7U) << 12;
	if (operand->index_size == 4)
		word |= 0x0800U;
	word |= scale_code << 9;

	/* A displacement that fits 8 bits uses the brief word. */
	symbolic = m68k_is_symbolic(&operand->expr);
	if (!symbolic && m68k_in_range(operand->expr.value, -128, 127)) {
		word |= (unsigned)(operand->expr.value & 0xFF);
		m68k_put_word(out, word);
		return 0;
	}

	/* Any other displacement uses the full word: bit 8 set, the base register added, the index added. */
	extension_offset = out->word_count * 2U;
	word |= 0x0100U;

	/* A number that fits 16 bits is a word base displacement. */
	if (!symbolic && m68k_in_range(operand->expr.value, -32768, 32767)) {
		word |= 0x0020U;
		m68k_put_word(out, word);
		m68k_put_word(out, (unsigned)(operand->expr.value & 0xFFFF));
		return 0;
	}

	/* Everything else, and every symbol, is a long base displacement; the field is 2 bytes after the extension word, which holds the program counter of a PC-relative mode. */
	word |= 0x0030U;
	m68k_put_word(out, word);
	pc_bias = 0;
	if (pc_relative)
		pc_bias = (int64_t)(out->word_count * 2U) - (int64_t)extension_offset;
	status = m68k_put_long_field(out, &operand->expr, pc_relative, pc_bias, message);
	if (status != 0)
		return -1;

	/* Succeeded: the extension words are written. */
	return 0;
}

/*
 * Appends the extension words of an effective address and gives its mode and register field: 0, or -1 with message set.
 *
 * allowed is the set of address classes the instruction accepts; imm_bytes is the size of an immediate operand.
 */
static int
m68k_encode_ea(
	struct m68k_encoded *out,
	const struct m68k_asm_operand *operand,
	unsigned allowed,
	unsigned imm_bytes,
	unsigned *field,
	const char **message)
{
	unsigned class_bit;
	unsigned reg;
	int status;

	/* Refuses an operand the instruction does not take in this place. */
	class_bit = m68k_operand_class(operand);
	if (class_bit == 0 || (allowed & class_bit) == 0) {
		*message = "invalid operand for this instruction";
		return -1;
	}

	/* The register number of the register modes and the base of the memory modes. */
	reg = operand->number;
	if (class_bit != M68K_EA_ABS_W && class_bit != M68K_EA_ABS_L && class_bit != M68K_EA_PC_DISP &&
	    class_bit != M68K_EA_PC_INDEX && class_bit != M68K_EA_IMM) {
		if (reg > 7) {
			*message = "bad register number";
			return -1;
		}
	}

	/* Each mode has its mode and register field and its extension words. */
	switch (class_bit) {
	case M68K_EA_DREG:
		*field = (M68K_MODE_DREG << 3) | reg;
		return 0;

	case M68K_EA_AREG:
		*field = (M68K_MODE_AREG << 3) | reg;
		return 0;

	case M68K_EA_IND:
		*field = (M68K_MODE_IND << 3) | reg;
		return 0;

	case M68K_EA_POSTINC:
		*field = (M68K_MODE_POSTINC << 3) | reg;
		return 0;

	case M68K_EA_PREDEC:
		*field = (M68K_MODE_PREDEC << 3) | reg;
		return 0;

	case M68K_EA_DISP:
		*field = (M68K_MODE_DISP << 3) | reg;
		status = m68k_put_word_field(out, &operand->expr, 0, 0, message);
		if (status != 0)
			return -1;
		return 0;

	case M68K_EA_INDEX:
		*field = (M68K_MODE_INDEX << 3) | reg;
		status = m68k_put_index(out, operand, 0, message);
		if (status != 0)
			return -1;
		return 0;

	case M68K_EA_PC_DISP:
		*field = (M68K_MODE_OTHER << 3) | M68K_REG_PC_DISP;
		status = m68k_put_word_field(out, &operand->expr, 1, 0, message);
		if (status != 0)
			return -1;
		return 0;

	case M68K_EA_PC_INDEX:
		*field = (M68K_MODE_OTHER << 3) | M68K_REG_PC_INDEX;
		status = m68k_put_index(out, operand, 1, message);
		if (status != 0)
			return -1;
		return 0;

	case M68K_EA_ABS_W:
		*field = (M68K_MODE_OTHER << 3) | M68K_REG_ABS_W;
		status = m68k_put_word_field(out, &operand->expr, 0, 0, message);
		if (status != 0)
			return -1;
		return 0;

	case M68K_EA_ABS_L:
		*field = (M68K_MODE_OTHER << 3) | M68K_REG_ABS_L;
		status = m68k_put_long_field(out, &operand->expr, 0, 0, message);
		if (status != 0)
			return -1;
		return 0;

	case M68K_EA_IMM:
		*field = (M68K_MODE_OTHER << 3) | M68K_REG_IMM;
		status = m68k_put_immediate(out, &operand->expr, imm_bytes, message);
		if (status != 0)
			return -1;
		return 0;

	default:
		break;
	}

	/* A class bit this function does not know is a bug of the caller. */
	zc_internal_error(__FILE__, __LINE__, "unknown effective address class");
	return -1;
}

/*
 * Chooses the operand size of an instruction: 0, or -1 with message set.
 *
 * allowed is the set of sizes the instruction takes; a missing suffix is default_size.
 * code is the size field of the operation word (0 byte, 1 word, 2 long) and bytes the size in bytes.
 */
static int
m68k_choose_size(
	const struct m68k_asm_inst *inst,
	unsigned allowed,
	enum m68k_size default_size,
	unsigned *code,
	unsigned *bytes,
	const char **message)
{
	enum m68k_size size;
	unsigned bit;

	/* A missing suffix takes the default. */
	size = inst->size;
	if (size == M68K_SIZE_NONE)
		size = default_size;

	/* Maps the suffix to its size field and its bit in the set of sizes. */
	switch (size) {
	case M68K_SIZE_B:
		*code = 0;
		*bytes = 1;
		bit = M68K_SZ_B;
		break;

	case M68K_SIZE_W:
		*code = 1;
		*bytes = 2;
		bit = M68K_SZ_W;
		break;

	case M68K_SIZE_L:
		*code = 2;
		*bytes = 4;
		bit = M68K_SZ_L;
		break;

	default:
		*message = "invalid operand size";
		return -1;
	}

	/* Refuses a size the instruction does not take. */
	if ((allowed & bit) == 0) {
		*message = "invalid operand size for this instruction";
		return -1;
	}

	/* Succeeded: the size is chosen. */
	return 0;
}

/*
 * Checks the number of operands: 0, or -1 with message set.
 */
static int
m68k_check_count(
	const struct m68k_asm_inst *inst,
	unsigned count,
	const char **message)
{
	/* The number written must be the number the form takes. */
	if (inst->operand_count != count) {
		*message = "wrong number of operands";
		return -1;
	}

	/* Succeeded: the count matches. */
	return 0;
}

/*
 * Encodes move, which becomes movea when the destination is an address register.
 *
 * The operation word is 00 ss DDD ddd SSS sss: the size (01 byte, 11 word, 10 long), the destination
 * register and mode, then the source mode and register.  The source's extension words come first.
 */
static int
m68k_encode_move(
	const struct m68k_asm_inst *inst,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned size_code;
	unsigned size_bytes;
	unsigned type_bits;
	unsigned source;
	unsigned destination;
	unsigned word;
	int status;

	/* Two operands, in the byte, word or long size. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;
	status = m68k_choose_size(inst, M68K_SZ_BWL, M68K_SIZE_W, &size_code, &size_bytes, message);
	if (status != 0)
		return -1;

	/* The size field of move is not the usual one: 01 byte, 11 word, 10 long. */
	type_bits = 3;
	if (size_bytes == 1)
		type_bits = 1;
	else if (size_bytes == 4)
		type_bits = 2;

	/* An address register as the source takes words and longs only. */
	if (inst->op[0].kind == M68K_OPD_AREG && size_bytes == 1) {
		*message = "a byte move cannot take an address register";
		return -1;
	}

	/* The operation word is filled in last. */
	m68k_put_word(out, 0);
	status = m68k_encode_ea(out, &inst->op[0], M68K_EA_ALL, size_bytes, &source, message);
	if (status != 0)
		return -1;

	/* An address register as the destination is movea: the size is word or long. */
	if (inst->op[1].kind == M68K_OPD_AREG) {
		if (size_bytes == 1) {
			*message = "a byte move cannot go to an address register";
			return -1;
		}
		if (inst->op[1].number > 7) {
			*message = "bad register number";
			return -1;
		}
		word = (type_bits << 12) | (inst->op[1].number << 9) | (M68K_MODE_AREG << 6) | source;
		out->words[0] = (uint16_t)word;
		return 0;
	}

	/* The destination is a data alterable place; its extension words follow the source's. */
	status = m68k_encode_ea(out, &inst->op[1], M68K_EA_DATA_ALTERABLE, size_bytes, &destination, message);
	if (status != 0)
		return -1;

	/* The destination's register is the upper of its fields, its mode the lower. */
	word = (type_bits << 12) | ((destination & 7U) << 9) | ((destination >> 3) << 6) | source;
	out->words[0] = (uint16_t)word;

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes movea: the destination is an address register and the size word or long.
 */
static int
m68k_encode_movea(
	const struct m68k_asm_inst *inst,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned size_code;
	unsigned size_bytes;
	unsigned source;
	unsigned word;
	int status;

	/* Two operands; the size is word or long. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;
	status = m68k_choose_size(inst, M68K_SZ_WL, M68K_SIZE_W, &size_code, &size_bytes, message);
	if (status != 0)
		return -1;

	/* The destination must be an address register. */
	if (inst->op[1].kind != M68K_OPD_AREG || inst->op[1].number > 7) {
		*message = "the destination of movea must be an address register";
		return -1;
	}

	/* The source is any effective address. */
	m68k_put_word(out, 0);
	status = m68k_encode_ea(out, &inst->op[0], M68K_EA_ALL, size_bytes, &source, message);
	if (status != 0)
		return -1;

	/* 00 ss DDD 001 SSS sss, with ss 11 for a word and 10 for a long. */
	word = ((size_bytes == 2 ? 3U : 2U) << 12) | (inst->op[1].number << 9) | (M68K_MODE_AREG << 6) | source;
	out->words[0] = (uint16_t)word;

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes moveq: 0111 rrr 0 dddddddd.
 */
static int
m68k_encode_moveq(
	const struct m68k_asm_inst *inst,
	struct m68k_encoded *out,
	const char **message)
{
	int status;

	/* Two operands: a constant that fits a signed byte, and a data register. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;
	if (inst->size != M68K_SIZE_NONE && inst->size != M68K_SIZE_L) {
		*message = "invalid operand size for this instruction";
		return -1;
	}
	if (inst->op[0].kind != M68K_OPD_IMM || m68k_is_symbolic(&inst->op[0].expr)) {
		*message = "the source of moveq must be a constant";
		return -1;
	}
	if (!m68k_in_range(inst->op[0].expr.value, -128, 127)) {
		*message = "moveq value out of range";
		return -1;
	}
	if (inst->op[1].kind != M68K_OPD_DREG || inst->op[1].number > 7) {
		*message = "the destination of moveq must be a data register";
		return -1;
	}

	/* The data register is bits 11-9 and the value is the low byte. */
	m68k_put_word(out, 0x7000U | (inst->op[1].number << 9) | (unsigned)(inst->op[0].expr.value & 0xFF));

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes lea (0100 aaa 111 ea) and pea (0100 1000 01 ea): the address of a control addressing mode.
 */
static int
m68k_encode_address_of(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned field;
	unsigned word;
	unsigned count;
	int status;

	/* Both are long only. */
	if (inst->size != M68K_SIZE_NONE && inst->size != M68K_SIZE_L) {
		*message = "invalid operand size for this instruction";
		return -1;
	}

	/* lea has a source and an address register; pea has a source. */
	count = 1;
	if (form->family == M68K_FAMILY_LEA)
		count = 2;
	status = m68k_check_count(inst, count, message);
	if (status != 0)
		return -1;
	if (form->family == M68K_FAMILY_LEA) {
		if (inst->op[1].kind != M68K_OPD_AREG || inst->op[1].number > 7) {
			*message = "the destination of lea must be an address register";
			return -1;
		}
	}

	/* The source is a control mode. */
	m68k_put_word(out, 0);
	status = m68k_encode_ea(out, &inst->op[0], M68K_EA_CONTROL, 4, &field, message);
	if (status != 0)
		return -1;

	/* The operation word. */
	if (form->family == M68K_FAMILY_LEA)
		word = 0x41C0U | (inst->op[1].number << 9) | field;
	else
		word = 0x4840U | field;
	out->words[0] = (uint16_t)word;

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes the one-operand instructions with a size field: clr, neg, negx, not and tst.
 */
static int
m68k_encode_unary(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned size_code;
	unsigned size_bytes;
	unsigned allowed;
	unsigned field;
	int status;

	/* One operand in the byte, word or long size. */
	status = m68k_check_count(inst, 1, message);
	if (status != 0)
		return -1;
	status = m68k_choose_size(inst, M68K_SZ_BWL, M68K_SIZE_W, &size_code, &size_bytes, message);
	if (status != 0)
		return -1;

	/* tst reads its operand, so it also takes an immediate value, PC-relative modes, and an address register (not as a byte). */
	allowed = M68K_EA_DATA_ALTERABLE;
	if (form->family == M68K_FAMILY_TST) {
		allowed = M68K_EA_DATA;
		if (size_bytes != 1)
			allowed |= M68K_EA_AREG;
	}

	/* The operand's extension words follow the operation word. */
	m68k_put_word(out, 0);
	status = m68k_encode_ea(out, &inst->op[0], allowed, size_bytes, &field, message);
	if (status != 0)
		return -1;
	out->words[0] = (uint16_t)(form->param | (size_code << 6) | field);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes adda, suba and cmpa: the destination is an address register, the source any address.
 *
 * Values referenced: [M68KPRM] ADDA, SUBA and CMPA opmode 011 for a word and 111 for a long.
 */
static int
m68k_encode_address_register(
	const struct m68k_asm_inst *inst,
	unsigned base,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned size_code;
	unsigned size_bytes;
	unsigned field;
	unsigned opmode;
	int status;

	/* Two operands; the size is word or long. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;
	status = m68k_choose_size(inst, M68K_SZ_WL, M68K_SIZE_W, &size_code, &size_bytes, message);
	if (status != 0)
		return -1;
	if (inst->op[1].kind != M68K_OPD_AREG || inst->op[1].number > 7) {
		*message = "the destination must be an address register";
		return -1;
	}

	/* The source's extension words follow. */
	m68k_put_word(out, 0);
	status = m68k_encode_ea(out, &inst->op[0], M68K_EA_ALL, size_bytes, &field, message);
	if (status != 0)
		return -1;

	/* The opmode is 011 for a word and 111 for a long. */
	opmode = 3;
	if (size_bytes == 4)
		opmode = 7;
	out->words[0] = (uint16_t)(base | (inst->op[1].number << 9) | (opmode << 6) | field);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes add, sub, and and or, and the forms with a data register that cmp and eor share.
 *
 * The opmode is 000, 001, 010 for byte, word, long with the data register as the destination, and
 * 100, 101, 110 with the data register as the source and a memory place as the destination.
 */
static int
m68k_encode_arith(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned size_code;
	unsigned size_bytes;
	unsigned allowed;
	unsigned field;
	unsigned register_number;
	unsigned opmode;
	int status;

	/* Two operands in the byte, word or long size. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;
	status = m68k_choose_size(inst, M68K_SZ_BWL, M68K_SIZE_W, &size_code, &size_bytes, message);
	if (status != 0)
		return -1;

	/* An address register as the destination is the adda or suba form. */
	if (inst->op[1].kind == M68K_OPD_AREG && (form->flags & M68K_F_ADDRESS_FORM) != 0)
		return m68k_encode_address_register(inst, (form->param & 0xF000U), out, message);

	/* A data register as the destination: the source is any address (an address register only as a word or a long). */
	m68k_put_word(out, 0);
	if (inst->op[1].kind == M68K_OPD_DREG) {
		if (inst->op[1].number > 7) {
			*message = "bad register number";
			return -1;
		}
		allowed = M68K_EA_DATA;
		if ((form->flags & M68K_F_AN_SOURCE) != 0 && size_bytes != 1)
			allowed |= M68K_EA_AREG;
		status = m68k_encode_ea(out, &inst->op[0], allowed, size_bytes, &field, message);
		if (status != 0)
			return -1;
		out->words[0] = (uint16_t)(form->param | (inst->op[1].number << 9) | (size_code << 6) | field);
		return 0;
	}

	/* A data register as the source and a memory place as the destination. */
	if (inst->op[0].kind != M68K_OPD_DREG || inst->op[0].number > 7) {
		*message = "invalid operands for this instruction";
		return -1;
	}
	register_number = inst->op[0].number;
	status = m68k_encode_ea(out, &inst->op[1], M68K_EA_MEMORY_ALTERABLE, size_bytes, &field, message);
	if (status != 0)
		return -1;
	opmode = 4U | size_code;
	out->words[0] = (uint16_t)(form->param | (register_number << 9) | (opmode << 6) | field);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes eor: a data register source and a data alterable destination, opmode 100, 101, 110.
 */
static int
m68k_encode_eor(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned size_code;
	unsigned size_bytes;
	unsigned field;
	int status;

	/* Two operands in the byte, word or long size. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;
	status = m68k_choose_size(inst, M68K_SZ_BWL, M68K_SIZE_W, &size_code, &size_bytes, message);
	if (status != 0)
		return -1;
	if (inst->op[0].kind != M68K_OPD_DREG || inst->op[0].number > 7) {
		*message = "the source of eor must be a data register";
		return -1;
	}

	/* The destination's extension words follow the operation word. */
	m68k_put_word(out, 0);
	status = m68k_encode_ea(out, &inst->op[1], M68K_EA_DATA_ALTERABLE, size_bytes, &field, message);
	if (status != 0)
		return -1;
	out->words[0] = (uint16_t)(form->param | (inst->op[0].number << 9) | ((4U | size_code) << 6) | field);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes cmp: a data register destination, or the cmpa form for an address register.
 */
static int
m68k_encode_cmp(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned size_code;
	unsigned size_bytes;
	unsigned allowed;
	unsigned field;
	int status;

	/* Two operands in the byte, word or long size. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;
	status = m68k_choose_size(inst, M68K_SZ_BWL, M68K_SIZE_W, &size_code, &size_bytes, message);
	if (status != 0)
		return -1;

	/* An address register as the destination is cmpa. */
	if (inst->op[1].kind == M68K_OPD_AREG)
		return m68k_encode_address_register(inst, form->param, out, message);

	/* A data register as the destination; the source may be an address register as a word or a long. */
	if (inst->op[1].kind != M68K_OPD_DREG || inst->op[1].number > 7) {
		*message = "the destination of cmp must be a register";
		return -1;
	}
	allowed = M68K_EA_DATA;
	if (size_bytes != 1)
		allowed |= M68K_EA_AREG;
	m68k_put_word(out, 0);
	status = m68k_encode_ea(out, &inst->op[0], allowed, size_bytes, &field, message);
	if (status != 0)
		return -1;
	out->words[0] = (uint16_t)(form->param | (inst->op[1].number << 9) | (size_code << 6) | field);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes addi, subi, andi, ori, eori and cmpi: an immediate source whose words come before the destination's.
 */
static int
m68k_encode_immediate(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned size_code;
	unsigned size_bytes;
	unsigned allowed;
	unsigned field;
	int status;

	/* Two operands in the byte, word or long size; the source is an immediate value. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;
	status = m68k_choose_size(inst, M68K_SZ_BWL, M68K_SIZE_W, &size_code, &size_bytes, message);
	if (status != 0)
		return -1;
	if (inst->op[0].kind != M68K_OPD_IMM) {
		*message = "the source must be an immediate value";
		return -1;
	}

	/* cmpi only reads its destination, so it takes PC-relative modes; the others write. */
	allowed = M68K_EA_DATA_ALTERABLE;
	if ((form->flags & M68K_F_COMPARE) != 0)
		allowed = M68K_EA_DATA_NO_IMMEDIATE;

	/* The immediate's words come first, then the destination's extension words. */
	m68k_put_word(out, 0);
	status = m68k_put_immediate(out, &inst->op[0].expr, size_bytes, message);
	if (status != 0)
		return -1;
	status = m68k_encode_ea(out, &inst->op[1], allowed, size_bytes, &field, message);
	if (status != 0)
		return -1;
	out->words[0] = (uint16_t)(form->param | (size_code << 6) | field);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes addq and subq: 0101 ddd f ss ea with the data 1 to 8 (8 is written as 0).
 */
static int
m68k_encode_quick(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned size_code;
	unsigned size_bytes;
	unsigned allowed;
	unsigned field;
	unsigned data;
	int status;

	/* Two operands in the byte, word or long size; the source is a constant from 1 to 8. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;
	status = m68k_choose_size(inst, M68K_SZ_BWL, M68K_SIZE_W, &size_code, &size_bytes, message);
	if (status != 0)
		return -1;
	if (inst->op[0].kind != M68K_OPD_IMM || m68k_is_symbolic(&inst->op[0].expr)) {
		*message = "the source must be a constant from 1 to 8";
		return -1;
	}
	if (!m68k_in_range(inst->op[0].expr.value, 1, 8)) {
		*message = "the quick value must be from 1 to 8";
		return -1;
	}
	data = (unsigned)(inst->op[0].expr.value & 7);

	/* An address register is a destination as a word or a long. */
	allowed = M68K_EA_DATA_ALTERABLE;
	if (size_bytes != 1)
		allowed |= M68K_EA_AREG;
	m68k_put_word(out, 0);
	status = m68k_encode_ea(out, &inst->op[1], allowed, size_bytes, &field, message);
	if (status != 0)
		return -1;
	out->words[0] = (uint16_t)(form->param | (data << 9) | (size_code << 6) | field);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes addx and subx: data registers, or two predecremented address registers.
 */
static int
m68k_encode_extended(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned size_code;
	unsigned size_bytes;
	unsigned memory_bit;
	int status;

	/* Two operands in the byte, word or long size. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;
	status = m68k_choose_size(inst, M68K_SZ_BWL, M68K_SIZE_W, &size_code, &size_bytes, message);
	if (status != 0)
		return -1;

	/* Both operands are data registers, or both are -(An). */
	memory_bit = 0;
	if (inst->op[0].kind == M68K_OPD_DREG && inst->op[1].kind == M68K_OPD_DREG) {
		memory_bit = 0;
	} else if (inst->op[0].kind == M68K_OPD_PREDEC && inst->op[1].kind == M68K_OPD_PREDEC) {
		memory_bit = 8;
	} else {
		*message = "the operands must be two data registers or two predecremented address registers";
		return -1;
	}
	if (inst->op[0].number > 7 || inst->op[1].number > 7) {
		*message = "bad register number";
		return -1;
	}

	/* The source register is bits 2-0 and the destination register is bits 11-9. */
	m68k_put_word(out, form->param | (inst->op[1].number << 9) | (size_code << 6) | memory_bit | inst->op[0].number);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes muls, mulu, divs, divu, divsl and divul in their word and long forms.
 *
 * The word forms are 1100 ddd 111 ea (muls), 1100 ddd 011 ea (mulu), 1000 ddd 111 ea (divs) and 1000 ddd 011
 * ea (divu).  The long forms are the operation word 0100 1100 0S ea (S 0 for multiply, 1 for divide) and an
 * extension word 0 Dl/Dq 0/1 (signed) 0/1 (64-bit) 000000 0 Dh/Dr, which comes before the operand's own words.
 */
static int
m68k_encode_muldiv(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned size_code;
	unsigned size_bytes;
	unsigned field;
	unsigned base;
	unsigned extension;
	unsigned low;
	unsigned high;
	int multiply;
	int sixty_four;
	int status;

	/* Two operands; the size is word or long, and divsl and divul are long only. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;
	multiply = (form->flags & M68K_F_MULTIPLY) != 0;
	if ((form->flags & M68K_F_LONG_ONLY) != 0)
		status = m68k_choose_size(inst, M68K_SZ_L, M68K_SIZE_L, &size_code, &size_bytes, message);
	else
		status = m68k_choose_size(inst, M68K_SZ_WL, M68K_SIZE_W, &size_code, &size_bytes, message);
	if (status != 0)
		return -1;

	/* The word forms: a data register destination, and any data source. */
	if (size_bytes == 2) {
		if (inst->op[1].kind != M68K_OPD_DREG || inst->op[1].number > 7) {
			*message = "the destination must be a data register";
			return -1;
		}
		m68k_put_word(out, 0);
		status = m68k_encode_ea(out, &inst->op[0], M68K_EA_DATA, 2, &field, message);
		if (status != 0)
			return -1;
		base = 0x80C0U;
		if (multiply)
			base = 0xC0C0U;
		if ((form->flags & M68K_F_SIGNED) != 0)
			base |= 0x0100U;
		out->words[0] = (uint16_t)(base | (inst->op[1].number << 9) | field);
		return 0;
	}

	/* The long forms: the destination is a register, or a register pair written high register first. */
	sixty_four = 0;
	high = 0;
	low = 0;
	if (inst->op[1].kind == M68K_OPD_DPAIR) {
		if (inst->op[1].number > 7 || inst->op[1].index_reg > 7) {
			*message = "bad register number";
			return -1;
		}

		/* The first register written is the high half (multiply) or the remainder (divide); the second is the low half or the quotient. */
		high = inst->op[1].number;
		low = inst->op[1].index_reg;
		if (multiply) {
			if (high == low) {
				*message = "the two registers of a 64-bit product must differ";
				return -1;
			}
			sixty_four = 1;
		} else if ((form->flags & M68K_F_LONG_ONLY) == 0) {
			if (high == low) {
				*message = "the two registers of a 64-bit dividend must differ";
				return -1;
			}
			sixty_four = 1;
		}
	} else if (inst->op[1].kind == M68K_OPD_DREG) {
		if (inst->op[1].number > 7) {
			*message = "bad register number";
			return -1;
		}
		if ((form->flags & M68K_F_LONG_ONLY) != 0) {
			*message = "divsl and divul need a register pair";
			return -1;
		}
		low = inst->op[1].number;
		high = 0;
		if (!multiply)
			high = low;
	} else {
		*message = "the destination must be a data register or a register pair";
		return -1;
	}

	/* The extension word: the low register or quotient, the signed bit, the 64-bit bit, the high register or remainder. */
	extension = (low << 12) | high;
	if ((form->flags & M68K_F_SIGNED) != 0)
		extension |= 0x0800U;
	if (sixty_four)
		extension |= 0x0400U;

	/* The operation word is filled in last; the extension word follows it, then the operand's words. */
	m68k_put_word(out, 0);
	m68k_put_word(out, extension);
	status = m68k_encode_ea(out, &inst->op[0], M68K_EA_DATA, 4, &field, message);
	if (status != 0)
		return -1;
	base = 0x4C40U;
	if (multiply)
		base = 0x4C00U;
	out->words[0] = (uint16_t)(base | field);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes asl, asr, lsl and lsr: a register shift (1110 ccc d ss i t0 rrr) or a memory shift of one bit (1110 0 tt d 11 ea).
 *
 * param is 2 * kind + left, with kind 0 for the arithmetic shifts and 1 for the logical shifts.  The count of
 * the register form is 1 to 8 (8 is written as 0) or a data register.
 */
static int
m68k_encode_shift(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned size_code;
	unsigned size_bytes;
	unsigned field;
	unsigned kind;
	unsigned left;
	unsigned count_field;
	unsigned register_flag;
	int status;

	/* The kind of shift and its direction. */
	kind = form->param >> 1;
	left = form->param & 1U;

	/* One operand is the memory form: a word, shifted by one bit. */
	if (inst->operand_count == 1) {
		status = m68k_choose_size(inst, M68K_SZ_W, M68K_SIZE_W, &size_code, &size_bytes, message);
		if (status != 0)
			return -1;
		m68k_put_word(out, 0);
		status = m68k_encode_ea(out, &inst->op[0], M68K_EA_MEMORY_ALTERABLE, 2, &field, message);
		if (status != 0)
			return -1;
		out->words[0] = (uint16_t)(0xE0C0U | (kind << 9) | (left << 8) | field);
		return 0;
	}

	/* Two operands is the register form, in the byte, word or long size. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;
	status = m68k_choose_size(inst, M68K_SZ_BWL, M68K_SIZE_W, &size_code, &size_bytes, message);
	if (status != 0)
		return -1;
	if (inst->op[1].kind != M68K_OPD_DREG || inst->op[1].number > 7) {
		*message = "the shifted operand must be a data register";
		return -1;
	}

	/* The count is a constant from 1 to 8, or a data register. */
	if (inst->op[0].kind == M68K_OPD_IMM) {
		if (m68k_is_symbolic(&inst->op[0].expr) || !m68k_in_range(inst->op[0].expr.value, 1, 8)) {
			*message = "the shift count must be from 1 to 8";
			return -1;
		}
		count_field = (unsigned)(inst->op[0].expr.value & 7);
		register_flag = 0;
	} else if (inst->op[0].kind == M68K_OPD_DREG) {
		if (inst->op[0].number > 7) {
			*message = "bad register number";
			return -1;
		}
		count_field = inst->op[0].number;
		register_flag = 1;
	} else {
		*message = "the shift count must be a constant or a data register";
		return -1;
	}

	/* The count, the direction, the size, the count kind, the shift kind and the register. */
	m68k_put_word(out, 0xE000U | (count_field << 9) | (left << 8) | (size_code << 6) | (register_flag << 5) | (kind << 3) | inst->op[1].number);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes ext (0100 100 opmode 000 rrr: 010 byte to word, 011 word to long) and extb (opmode 111, byte to long).
 */
static int
m68k_encode_ext(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned opmode;
	int status;

	/* One data register. */
	status = m68k_check_count(inst, 1, message);
	if (status != 0)
		return -1;
	if (inst->op[0].kind != M68K_OPD_DREG || inst->op[0].number > 7) {
		*message = "the operand must be a data register";
		return -1;
	}

	/* extb is long only; ext is word (no suffix) or long. */
	if (form->param == 1) {
		if (inst->size != M68K_SIZE_NONE && inst->size != M68K_SIZE_L) {
			*message = "invalid operand size for this instruction";
			return -1;
		}
		opmode = 7;
	} else if (inst->size == M68K_SIZE_L) {
		opmode = 3;
	} else if (inst->size == M68K_SIZE_W || inst->size == M68K_SIZE_NONE) {
		opmode = 2;
	} else {
		*message = "invalid operand size for this instruction";
		return -1;
	}

	/* The operation word. */
	m68k_put_word(out, 0x4800U | (opmode << 6) | inst->op[0].number);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes swap: 0100 1000 0100 0rrr.
 */
static int
m68k_encode_swap(
	const struct m68k_asm_inst *inst,
	struct m68k_encoded *out,
	const char **message)
{
	int status;

	/* One data register, a word. */
	status = m68k_check_count(inst, 1, message);
	if (status != 0)
		return -1;
	if (inst->size != M68K_SIZE_NONE && inst->size != M68K_SIZE_W) {
		*message = "invalid operand size for this instruction";
		return -1;
	}
	if (inst->op[0].kind != M68K_OPD_DREG || inst->op[0].number > 7) {
		*message = "the operand must be a data register";
		return -1;
	}
	m68k_put_word(out, 0x4840U | inst->op[0].number);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes cas: 0000 1ss0 11 ea, then the extension word 0000 000 Du 000 Dc.
 *
 * The operands are written Dc, Du, ea; the effective address is a memory alterable mode.
 *
 * Values referenced: [M68KPRM] CAS (4-67): the operation word is 0000 1 SIZE 0 11 and the effective address, the size
 * field is 01 byte, 10 word and 11 long; the extension word has the update register Du in bits 8 to 6 and the compare
 * register Dc in bits 2 to 0; the effective address is a memory alterable mode.
 */
static int
m68k_encode_cas(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned size_code;
	unsigned size_bytes;
	unsigned field;
	int status;

	/* Three operands: the compare and update data registers, and the memory operand. */
	status = m68k_check_count(inst, 3, message);
	if (status != 0)
		return -1;
	status = m68k_choose_size(inst, M68K_SZ_BWL, M68K_SIZE_W, &size_code, &size_bytes, message);
	if (status != 0)
		return -1;
	if (inst->op[0].kind != M68K_OPD_DREG || inst->op[0].number > 7 ||
	    inst->op[1].kind != M68K_OPD_DREG || inst->op[1].number > 7) {
		*message = "the compare and update operands must be data registers";
		return -1;
	}

	/* The operation word, then the extension word, then the memory operand's own words. */
	m68k_put_word(out, 0);
	m68k_put_word(out, (inst->op[1].number << 6) | inst->op[0].number);
	status = m68k_encode_ea(out, &inst->op[2], M68K_EA_MEMORY_ALTERABLE, size_bytes, &field, message);
	if (status != 0)
		return -1;
	out->words[0] = (uint16_t)(form->param | ((size_code + 1U) << 9) | field);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Gives the number of operands the mnemonic takes at most: 3 for cas, 2 for every other.
 */
static unsigned
m68k_operand_limit(
	const char *mnemonic)
{
	struct m68k_form form;
	char name[M68K_MNEMONIC_SIZE];
	int found;
	int status;

	/* An unknown mnemonic is refused later; it keeps the usual limit. */
	status = m68k_fold_mnemonic(mnemonic, name, sizeof(name));
	if (status != 0)
		return 2;
	found = m68k_find_form(name, &form);
	if (found && form.family == M68K_FAMILY_CAS)
		return 3;
	return 2;
}

/*
 * Encodes Scc: 0101 cccc 11 ea on a data alterable byte.
 */
static int
m68k_encode_scc(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned field;
	int status;

	/* One operand, a byte. */
	status = m68k_check_count(inst, 1, message);
	if (status != 0)
		return -1;
	if (inst->size != M68K_SIZE_NONE && inst->size != M68K_SIZE_B) {
		*message = "invalid operand size for this instruction";
		return -1;
	}
	m68k_put_word(out, 0);
	status = m68k_encode_ea(out, &inst->op[0], M68K_EA_DATA_ALTERABLE, 1, &field, message);
	if (status != 0)
		return -1;
	out->words[0] = (uint16_t)(0x50C0U | (form->param << 8) | field);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes bra, bsr and Bcc: 0110 cccc dddddddd, the 8-bit displacement 0 meaning a 16-bit one follows and 0xFF a 32-bit one.
 *
 * The program counter of a branch is the address of the instruction plus 2.  A target that holds a symbol is a
 * PC-relative fixup; a target that is a constant is the distance from the start of the instruction.
 */
static int
m68k_encode_branch(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	const struct m68k_asm_operand *target;
	unsigned word;
	int64_t displacement;
	int direct;
	int status;

	/* One operand: a target expression.  The sizes are .s or .b (8 bits), .w (the default) and .l. */
	status = m68k_check_count(inst, 1, message);
	if (status != 0)
		return -1;
	target = &inst->op[0];
	if (target->kind != M68K_OPD_TARGET && target->kind != M68K_OPD_ABS_L) {
		*message = "the operand of a branch must be a target";
		return -1;
	}
	if (target->expr.modifier != 0) {
		*message = "relocation modifier not allowed";
		return -1;
	}
	if (inst->size != M68K_SIZE_NONE && inst->size != M68K_SIZE_B && inst->size != M68K_SIZE_S &&
	    inst->size != M68K_SIZE_W && inst->size != M68K_SIZE_L) {
		*message = "invalid operand size for this instruction";
		return -1;
	}
	word = 0x6000U | (form->param << 8);

	/* A constant TARGET is a distance from the start of the instruction: the displacement is that less 2. */
	direct = 0;
	displacement = 0;
	if (target->kind == M68K_OPD_TARGET && !m68k_is_symbolic(&target->expr)) {
		direct = 1;
		displacement = target->expr.value - 2;
	}

	/* The 8-bit form. */
	if (inst->size == M68K_SIZE_B || inst->size == M68K_SIZE_S) {
		if (direct) {
			if (!m68k_in_range(displacement, -128, 127) || displacement == 0 || displacement == -1) {
				*message = "branch displacement out of range for an 8-bit branch";
				return -1;
			}
			m68k_put_word(out, word | (unsigned)(displacement & 0xFF));
			return 0;
		}
		m68k_put_word(out, word);
		m68k_add_fixup(out, 1, 1, 1, M68K_RELOC_PC8, &target->expr, -1);
		return 0;
	}

	/* The 32-bit form: the low byte is 0xFF and a long displacement follows. */
	if (inst->size == M68K_SIZE_L) {
		m68k_put_word(out, word | 0xFFU);
		if (direct) {
			if (!m68k_in_range(displacement, -2147483647 - 1, 2147483647)) {
				*message = "branch displacement out of range";
				return -1;
			}
			m68k_put_long(out, (uint64_t)displacement);
			return 0;
		}
		m68k_add_fixup(out, 2, 4, 1, M68K_RELOC_PC32, &target->expr, 0);
		m68k_put_long(out, 0);
		return 0;
	}

	/* The 16-bit form, the default: the low byte is 0 and a word displacement follows. */
	m68k_put_word(out, word);
	if (direct) {
		if (!m68k_in_range(displacement, -32768, 32767)) {
			*message = "branch displacement out of range";
			return -1;
		}
		m68k_put_word(out, (unsigned)(displacement & 0xFFFF));
		return 0;
	}
	m68k_add_fixup(out, 2, 2, 1, M68K_RELOC_PC16, &target->expr, 0);
	m68k_put_word(out, 0);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes jsr (0100 1110 10 ea) and jmp (0100 1110 11 ea) on a control addressing mode.
 */
static int
m68k_encode_jump(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned field;
	int status;

	/* One control operand, unsized. */
	status = m68k_check_count(inst, 1, message);
	if (status != 0)
		return -1;
	if (inst->size != M68K_SIZE_NONE) {
		*message = "invalid operand size for this instruction";
		return -1;
	}
	m68k_put_word(out, 0);
	status = m68k_encode_ea(out, &inst->op[0], M68K_EA_CONTROL, 4, &field, message);
	if (status != 0)
		return -1;
	out->words[0] = (uint16_t)(form->param | field);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes link: the word form is 0100 1110 0101 0rrr and a word displacement, the long form 0100 1000 0000 1rrr and a long one.
 */
static int
m68k_encode_link(
	const struct m68k_asm_inst *inst,
	struct m68k_encoded *out,
	const char **message)
{
	int status;

	/* An address register and an immediate displacement. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;
	if (inst->op[0].kind != M68K_OPD_AREG || inst->op[0].number > 7) {
		*message = "the first operand of link must be an address register";
		return -1;
	}
	if (inst->op[1].kind != M68K_OPD_IMM) {
		*message = "the second operand of link must be an immediate displacement";
		return -1;
	}

	/* The long form is chosen by the .l suffix. */
	if (inst->size == M68K_SIZE_L) {
		m68k_put_word(out, 0x4808U | inst->op[0].number);
		status = m68k_put_immediate(out, &inst->op[1].expr, 4, message);
		if (status != 0)
			return -1;
		return 0;
	}
	if (inst->size != M68K_SIZE_NONE && inst->size != M68K_SIZE_W) {
		*message = "invalid operand size for this instruction";
		return -1;
	}

	/* The word form: the displacement is a signed 16-bit value. */
	if (!m68k_is_symbolic(&inst->op[1].expr) && !m68k_in_range(inst->op[1].expr.value, -32768, 32767)) {
		*message = "link displacement out of range";
		return -1;
	}
	m68k_put_word(out, 0x4E50U | inst->op[0].number);
	status = m68k_put_immediate(out, &inst->op[1].expr, 2, message);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes unlk: 0100 1110 0101 1rrr.
 */
static int
m68k_encode_unlk(
	const struct m68k_asm_inst *inst,
	struct m68k_encoded *out,
	const char **message)
{
	int status;

	/* One address register, unsized. */
	status = m68k_check_count(inst, 1, message);
	if (status != 0)
		return -1;
	if (inst->size != M68K_SIZE_NONE) {
		*message = "invalid operand size for this instruction";
		return -1;
	}
	if (inst->op[0].kind != M68K_OPD_AREG || inst->op[0].number > 7) {
		*message = "the operand must be an address register";
		return -1;
	}
	m68k_put_word(out, 0x4E58U | inst->op[0].number);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Returns the register mask a movem operand stands for: 1 and the mask, or 0 when the operand is no register list.
 *
 * A single data or address register is a list of one.  Bit 0 is d0 and bit 15 is a7.
 */
static int
m68k_register_mask(
	const struct m68k_asm_operand *operand,
	uint32_t *mask)
{
	/* A list carries its mask. */
	if (operand->kind == M68K_OPD_REGLIST) {
		*mask = operand->reglist;
		return 1;
	}

	/* A single register is a list of one. */
	if (operand->kind == M68K_OPD_DREG && operand->number < 8) {
		*mask = (uint32_t)1 << (M68K_REGLIST_DATA_SHIFT + operand->number);
		return 1;
	}
	if (operand->kind == M68K_OPD_AREG && operand->number < 8) {
		*mask = (uint32_t)1 << (M68K_REGLIST_ADDR_SHIFT + operand->number);
		return 1;
	}

	/* Anything else is not a list. */
	return 0;
}

/*
 * Encodes movem: 0100 1d00 1s ea, the register mask word, then the operand's extension words.
 *
 * The bit d is 0 for registers to memory and 1 for memory to registers; the bit s is 0 for words and 1 for longs.
 * The mask of the predecrement mode runs the other way: bit 0 is a7 and bit 15 is d0.
 */
static int
m68k_encode_movem(
	const struct m68k_asm_inst *inst,
	struct m68k_encoded *out,
	const char **message)
{
	const struct m68k_asm_operand *memory;
	uint32_t mask;
	uint32_t reversed;
	unsigned size_code;
	unsigned size_bytes;
	unsigned allowed;
	unsigned field;
	unsigned word;
	unsigned bit;
	int to_memory;
	int first_is_list;
	int second_is_list;
	uint32_t second_mask;
	int status;

	/* Two operands in the word or long size. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;
	status = m68k_choose_size(inst, M68K_SZ_WL, M68K_SIZE_W, &size_code, &size_bytes, message);
	if (status != 0)
		return -1;

	/* One operand is the register list and the other is memory. */
	second_mask = 0;
	first_is_list = m68k_register_mask(&inst->op[0], &mask);
	second_is_list = m68k_register_mask(&inst->op[1], &second_mask);
	if (first_is_list == second_is_list) {
		*message = "movem needs a register list and a memory operand";
		return -1;
	}
	to_memory = first_is_list;
	if (to_memory) {
		memory = &inst->op[1];
		allowed = M68K_EA_MOVEM_STORE;
	} else {
		memory = &inst->op[0];
		mask = second_mask;
		allowed = M68K_EA_MOVEM_LOAD;
	}
	if ((mask >> 16) != 0) {
		*message = "movem takes data and address registers only";
		return -1;
	}

	/* The predecrement mode reverses the mask. */
	if (memory->kind == M68K_OPD_PREDEC) {
		reversed = 0;
		for (bit = 0;
		     bit < 16;
		     bit++) {
			if ((mask & ((uint32_t)1 << bit)) != 0)
				reversed |= (uint32_t)1 << (15 - bit);
		}
		mask = reversed;
	}

	/* The operation word, the mask word and the operand's extension words. */
	m68k_put_word(out, 0);
	m68k_put_word(out, (unsigned)(mask & 0xFFFFU));
	status = m68k_encode_ea(out, memory, allowed, 4, &field, message);
	if (status != 0)
		return -1;
	word = 0x4880U | (size_code == 2 ? 0x0040U : 0U) | field;
	if (!to_memory)
		word |= 0x0400U;
	out->words[0] = (uint16_t)word;

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes trap: 0100 1110 0100 vvvv.
 */
static int
m68k_encode_trap(
	const struct m68k_asm_inst *inst,
	struct m68k_encoded *out,
	const char **message)
{
	int status;

	/* One constant from 0 to 15, unsized. */
	status = m68k_check_count(inst, 1, message);
	if (status != 0)
		return -1;
	if (inst->size != M68K_SIZE_NONE) {
		*message = "invalid operand size for this instruction";
		return -1;
	}
	if (inst->op[0].kind != M68K_OPD_IMM || m68k_is_symbolic(&inst->op[0].expr)) {
		*message = "the trap vector must be a constant";
		return -1;
	}
	if (!m68k_in_range(inst->op[0].expr.value, 0, 15)) {
		*message = "the trap vector must be from 0 to 15";
		return -1;
	}
	m68k_put_word(out, 0x4E40U | (unsigned)inst->op[0].expr.value);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes the instructions without operands: nop, rts and illegal.
 */
static int
m68k_encode_noarg(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	int status;

	/* No operand and no size. */
	status = m68k_check_count(inst, 0, message);
	if (status != 0)
		return -1;
	if (inst->size != M68K_SIZE_NONE) {
		*message = "invalid operand size for this instruction";
		return -1;
	}
	m68k_put_word(out, form->param);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Appends the immediate operand of a floating point instruction in the data format of the instruction: 0, or -1 with message set.
 *
 * A byte, a word and a long word are integers, written as the immediate value of the integer instructions.  A single
 * and a double precision value are given as their bits (the value of #0x3f800000 is 1.0): 4 and 8 bytes.  An extended
 * precision value has 96 bits, which an expression cannot hold, so it is refused.  A symbol is only accepted where
 * the immediate of the integer instructions accepts one.
 */
static int
m68k_put_fp_immediate(
	struct m68k_encoded *out,
	const struct as_expr *expr,
	enum m68k_size size,
	const char **message)
{
	int status;

	/* A relocation modifier has no meaning on this target. */
	if (expr->modifier != 0) {
		*message = "relocation modifier not allowed";
		return -1;
	}

	/* The integer formats are the integer immediates. */
	if (size == M68K_SIZE_B)
		return m68k_put_immediate(out, expr, 1, message);
	if (size == M68K_SIZE_W)
		return m68k_put_immediate(out, expr, 2, message);
	if (size == M68K_SIZE_L)
		return m68k_put_immediate(out, expr, 4, message);

	/* The bits of a real number are a number, never a symbol, and an extended number does not fit an expression. */
	if (size == M68K_SIZE_X) {
		*message = "an extended precision immediate cannot be written";
		return -1;
	}
	if (m68k_is_symbolic(expr)) {
		*message = "the bits of a floating point immediate cannot hold a symbol";
		return -1;
	}

	/* Single precision: the 32 bits. */
	if (size == M68K_SIZE_S) {
		status = m68k_put_immediate(out, expr, 4, message);
		if (status != 0)
			return -1;
		return 0;
	}

	/* Double precision: the 64 bits, the high long word first. */
	m68k_put_long(out, (uint64_t)expr->value >> 32);
	m68k_put_long(out, (uint64_t)expr->value);

	/* Succeeded: the immediate is written. */
	return 0;
}

/*
 * Appends the extension words of the effective address of a floating point operand and gives its mode and register field: 0, or -1 with message set.
 *
 * size is the data format, which decides how an immediate value is written.  A data register holds only the
 * formats of one long word or less, so it is refused for the double and extended formats.
 */
static int
m68k_encode_fp_ea(
	struct m68k_encoded *out,
	const struct m68k_asm_operand *operand,
	unsigned allowed,
	enum m68k_size size,
	unsigned *field,
	const char **message)
{
	unsigned class_bit;
	int status;

	/* An immediate value is written in the data format. */
	class_bit = m68k_operand_class(operand);
	if (class_bit == M68K_EA_IMM && (allowed & M68K_EA_IMM) != 0) {
		*field = (M68K_MODE_OTHER << 3) | M68K_REG_IMM;
		status = m68k_put_fp_immediate(out, &operand->expr, size, message);
		if (status != 0)
			return -1;
		return 0;
	}

	/* A double or an extended number does not fit a data register. */
	if (size == M68K_SIZE_D || size == M68K_SIZE_X)
		allowed &= ~M68K_EA_DREG;

	/* The other modes are the modes of the integer instructions. */
	status = m68k_encode_ea(out, operand, allowed & ~M68K_EA_IMM, 0, field, message);
	if (status != 0)
		return -1;

	/* Succeeded: the address is encoded. */
	return 0;
}

/*
 * Chooses the data format of a floating point instruction: 0 with the size and its code in the source
 * specifier field, or -1 with message set.
 *
 * Values referenced: [M68KPRM] FMOVE, the source specifier field: long 000, single 001, extended 010, word 100,
 * double 101, byte 110 (packed decimal, 011 and 111, is not written).  A size left out is extended.
 */
static int
m68k_fp_choose_size(
	const struct m68k_asm_inst *inst,
	enum m68k_size *size,
	unsigned *code,
	const char **message)
{
	/* A missing suffix is extended precision. */
	*size = inst->size;
	if (*size == M68K_SIZE_NONE)
		*size = M68K_SIZE_X;

	/* Each format has its code. */
	switch (*size) {
	case M68K_SIZE_L:
		*code = 0;
		return 0;

	case M68K_SIZE_S:
		*code = 1;
		return 0;

	case M68K_SIZE_X:
		*code = 2;
		return 0;

	case M68K_SIZE_W:
		*code = 4;
		return 0;

	case M68K_SIZE_D:
		*code = 5;
		return 0;

	case M68K_SIZE_B:
		*code = 6;
		return 0;

	default:
		break;
	}

	/* Another suffix is no data format. */
	*message = "invalid operand size for this instruction";
	return -1;
}

/*
 * Checks that a floating point register operand names fp0 to fp7: 0, or -1 with message set.
 */
static int
m68k_check_fp_register(
	const struct m68k_asm_operand *operand,
	const char **message)
{
	/* The number is the hardware number. */
	if (operand->number > 7) {
		*message = "bad register number";
		return -1;
	}

	/* Succeeded: the register is valid. */
	return 0;
}

/*
 * Encodes the words of a floating point operation whose source is a floating point register or an effective address.
 *
 * tail is the part of the command word that does not depend on the source: the destination register in bits 9 to
 * 7 and the operation in bits 6 to 0.  A register source is the field in bits 12 to 10 with R/M 0; an effective
 * address source sets R/M and gives the data format in bits 12 to 10, and the effective address words follow the command word.
 *
 * Values referenced: [M68KPRM] the command word of FABS and the others (Section 8, the instruction format
 * summary): 0 R/M 0 source-specifier destination-register opmode, in an operation word 1111 001 000 mode register.
 */
static int
m68k_encode_fp_source(
	const struct m68k_asm_inst *inst,
	const struct m68k_asm_operand *source,
	unsigned tail,
	struct m68k_encoded *out,
	const char **message)
{
	enum m68k_size size;
	unsigned code;
	unsigned field;
	int status;

	/* The operation word is filled in last. */
	m68k_put_word(out, 0);

	/* A register source: always extended precision, and the effective address field is zero. */
	if (source->kind == M68K_OPD_FREG) {
		status = m68k_check_fp_register(source, message);
		if (status != 0)
			return -1;
		if (inst->size != M68K_SIZE_NONE && inst->size != M68K_SIZE_X) {
			*message = "a register source is extended precision";
			return -1;
		}
		m68k_put_word(out, (source->number << 10) | tail);
		out->words[0] = 0xF200U;
		return 0;
	}

	/* A memory or immediate source: R/M is set and the data format is chosen by the suffix. */
	status = m68k_fp_choose_size(inst, &size, &code, message);
	if (status != 0)
		return -1;
	m68k_put_word(out, 0x4000U | (code << 10) | tail);
	status = m68k_encode_fp_ea(out, source, M68K_EA_DATA, size, &field, message);
	if (status != 0)
		return -1;
	out->words[0] = (uint16_t)(0xF200U | field);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes the floating point operations that read a source and write a destination register: fadd, fsqrt, fcmp and the others.
 *
 * Two operands, source then destination; an operation that reads and writes the same register (the monadic ones)
 * may be written with the register once.
 */
static int
m68k_encode_farith(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	const struct m68k_asm_operand *source;
	unsigned destination;
	int status;

	/* One register for a monadic operation, else two operands. */
	source = &inst->op[0];
	if (inst->operand_count == 1 && (form->flags & M68K_F_FP_MONADIC) != 0 && source->kind == M68K_OPD_FREG) {
		destination = source->number;
	} else {
		status = m68k_check_count(inst, 2, message);
		if (status != 0)
			return -1;
		if (inst->op[1].kind != M68K_OPD_FREG) {
			*message = "the destination must be a floating point register";
			return -1;
		}
		destination = inst->op[1].number;
	}
	if (destination > 7) {
		*message = "bad register number";
		return -1;
	}

	/* The destination register is bits 9 to 7 of the command word, the operation bits 6 to 0. */
	status = m68k_encode_fp_source(inst, source, (destination << 7) | form->param, out, message);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes ftst: one source, and the destination field of the command word is zero.
 */
static int
m68k_encode_ftst(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	int status;

	/* One operand, the source. */
	status = m68k_check_count(inst, 1, message);
	if (status != 0)
		return -1;
	status = m68k_encode_fp_source(inst, &inst->op[0], form->param, out, message);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes fsincos: a source, then the cosine register and the sine register written as fpc:fps.
 *
 * Values referenced: [M68KPRM] FSINCOS: the destination register field is FPs (the sine) and the opmode is 0110
 * followed by FPc (the cosine).
 */
static int
m68k_encode_fsincos(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	const struct m68k_asm_operand *pair;
	int status;

	/* A source and a pair of floating point registers. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;
	pair = &inst->op[1];
	if (pair->kind != M68K_OPD_FPAIR) {
		*message = "the destination must be two floating point registers";
		return -1;
	}
	if (pair->number > 7 || pair->index_reg > 7) {
		*message = "bad register number";
		return -1;
	}
	status = m68k_encode_fp_source(inst, &inst->op[0], (pair->index_reg << 7) | form->param | pair->number, out, message);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes fmovecr: the offset of a constant in the coprocessor's ROM, and the destination register.
 *
 * Values referenced: [M68KPRM] FMOVECR: the command word is 010 111 destination register and the 7-bit ROM offset.
 */
static int
m68k_encode_fmovecr(
	const struct m68k_asm_inst *inst,
	struct m68k_encoded *out,
	const char **message)
{
	const struct m68k_asm_operand *offset;
	int status;

	/* An immediate offset and a register, extended precision. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;
	if (inst->size != M68K_SIZE_NONE && inst->size != M68K_SIZE_X) {
		*message = "invalid operand size for this instruction";
		return -1;
	}
	offset = &inst->op[0];
	if (offset->kind != M68K_OPD_IMM || inst->op[1].kind != M68K_OPD_FREG) {
		*message = "invalid operand for this instruction";
		return -1;
	}
	status = m68k_check_fp_register(&inst->op[1], message);
	if (status != 0)
		return -1;

	/* The offset is a number of seven bits. */
	if (m68k_is_symbolic(&offset->expr) || !m68k_in_range(offset->expr.value, 0, 127)) {
		*message = "the ROM offset must be a number from 0 to 127";
		return -1;
	}
	m68k_put_word(out, 0xF200U);
	m68k_put_word(out, 0x5C00U | (inst->op[1].number << 7) | (unsigned)offset->expr.value);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Tells which control register an operand is: 4 for fpcr, 2 for fpsr, 1 for fpiar (the register select field of
 * the command word, bit 12 to 10), or 0 when it is none of them.
 */
static unsigned
m68k_control_select(
	const struct m68k_asm_operand *operand)
{
	/* The register select field has one bit per register: fpcr, fpsr, fpiar. */
	if (operand->kind == M68K_OPD_FPCR)
		return 4;
	if (operand->kind == M68K_OPD_FPSR)
		return 2;
	if (operand->kind == M68K_OPD_FPIAR)
		return 1;

	/* Another operand is no control register. */
	return 0;
}

/*
 * Encodes the move of one control register to or from an effective address (fmove.l).
 *
 * Values referenced: [M68KPRM] FMOVE (system control register): the command word is 10 dr then the register
 * select field in bits 12 to 10 (100 fpcr, 010 fpsr, 001 fpiar), dr 1 for a move to the effective address.  Every
 * mode is allowed as the source, the alterable ones as the destination; an address register only for fpiar.
 */
static int
m68k_encode_control_move(
	const struct m68k_asm_inst *inst,
	unsigned select,
	const struct m68k_asm_operand *target,
	int store,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned allowed;
	unsigned field;
	int status;

	/* The size is a long word. */
	if (inst->size != M68K_SIZE_NONE && inst->size != M68K_SIZE_L) {
		*message = "invalid operand size for this instruction";
		return -1;
	}

	/* The modes of the effective address. */
	allowed = M68K_EA_ALL;
	if (store)
		allowed = M68K_EA_ALTERABLE;
	if (select != 1)
		allowed &= ~M68K_EA_AREG;

	/* The command word comes before the words of the effective address. */
	m68k_put_word(out, 0);
	if (store)
		m68k_put_word(out, 0xA000U | (select << 10));
	else
		m68k_put_word(out, 0x8000U | (select << 10));
	status = m68k_encode_fp_ea(out, target, allowed, M68K_SIZE_L, &field, message);
	if (status != 0)
		return -1;
	out->words[0] = (uint16_t)(0xF200U | field);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes fmove: between floating point registers or from an effective address (an operation with the opmode
 * 0), from a register to an effective address, and to or from a control register.
 *
 * Values referenced: [M68KPRM] FMOVE (register to memory): the command word is 011, the destination format in
 * bits 12 to 10, the source register in bits 9 to 7 and the k-factor (zero unless packed decimal).
 */
static int
m68k_encode_fmove(
	const struct m68k_asm_inst *inst,
	struct m68k_encoded *out,
	const char **message)
{
	static const struct m68k_form move_form = { M68K_FAMILY_FARITH, 0, 0 };
	enum m68k_size size;
	unsigned select;
	unsigned code;
	unsigned field;
	int status;

	/* Two operands. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;

	/* A control register on either side is the control register move. */
	select = m68k_control_select(&inst->op[0]);
	if (select != 0)
		return m68k_encode_control_move(inst, select, &inst->op[1], 1, out, message);
	select = m68k_control_select(&inst->op[1]);
	if (select != 0)
		return m68k_encode_control_move(inst, select, &inst->op[0], 0, out, message);

	/* A source that is not a register, or a register to a register, is the operation with the opmode 0. */
	if (inst->op[0].kind != M68K_OPD_FREG || inst->op[1].kind == M68K_OPD_FREG)
		return m68k_encode_farith(inst, &move_form, out, message);

	/* A register to an effective address: the data format is the destination's. */
	status = m68k_check_fp_register(&inst->op[0], message);
	if (status != 0)
		return -1;
	status = m68k_fp_choose_size(inst, &size, &code, message);
	if (status != 0)
		return -1;
	m68k_put_word(out, 0);
	m68k_put_word(out, 0x6000U | (code << 10) | (inst->op[0].number << 7));
	status = m68k_encode_fp_ea(out, &inst->op[1], M68K_EA_DATA_ALTERABLE, size, &field, message);
	if (status != 0)
		return -1;
	out->words[0] = (uint16_t)(0xF200U | field);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Tells whether an operand of fmovem is a list of registers: a list, one floating point register or one control register.
 */
static int
m68k_fmovem_is_list(
	const struct m68k_asm_operand *operand)
{
	unsigned select;

	/* A list or a floating point register. */
	if (operand->kind == M68K_OPD_REGLIST || operand->kind == M68K_OPD_FREG)
		return 1;

	/* One control register. */
	select = m68k_control_select(operand);
	if (select != 0)
		return 1;

	/* Another operand is the effective address or the data register of a dynamic list. */
	return 0;
}

/*
 * Encodes fmovem: several floating point data registers or control registers to or from memory.
 *
 * The registers are a list written out (the data registers fp0 to fp7, or the control registers), or a data
 * register that holds the mask when the data registers are moved.  One control register is the control
 * register move of fmove.
 *
 * Values referenced: [M68KPRM] FMOVEM (data registers): the command word is 11 dr then mode (00 static list with
 * a predecrement address, 01 dynamic list with a predecrement address, 10 static list with a postincrement or a
 * control address, 11 dynamic list with such an address), 000 and the 8-bit list; the list of a predecrement
 * address has fp7 in bit 7 and fp0 in bit 0, the other has fp0 in bit 7 and fp7 in bit 0; a dynamic list has the
 * data register in bits 6 to 4.  FMOVEM (control registers): the command word is 10 dr and the register list in bits 12 to 10
 * (fpcr, fpsr, fpiar), in this order whatever the mode of the address.
 */
static int
m68k_encode_fmovem(
	const struct m68k_asm_inst *inst,
	struct m68k_encoded *out,
	const char **message)
{
	const struct m68k_asm_operand *list;
	const struct m68k_asm_operand *target;
	unsigned select;
	unsigned data;
	unsigned control;
	unsigned list_bits;
	unsigned allowed;
	unsigned mode;
	unsigned command;
	unsigned field;
	unsigned number;
	int store;
	int dynamic;
	int status;

	/* Two operands: a list of registers and an effective address, in either order. */
	status = m68k_check_count(inst, 2, message);
	if (status != 0)
		return -1;
	dynamic = 0;
	if (m68k_fmovem_is_list(&inst->op[0]) && m68k_fmovem_is_list(&inst->op[1])) {
		*message = "invalid operand for this instruction";
		return -1;
	}
	if (m68k_fmovem_is_list(&inst->op[0])) {
		store = 1;
	} else if (m68k_fmovem_is_list(&inst->op[1])) {
		store = 0;
	} else if (inst->op[0].kind == M68K_OPD_DREG) {
		store = 1;
		dynamic = 1;
	} else if (inst->op[1].kind == M68K_OPD_DREG) {
		store = 0;
		dynamic = 1;
	} else {
		*message = "invalid operand for this instruction";
		return -1;
	}
	list = &inst->op[0];
	target = &inst->op[1];
	if (!store) {
		list = &inst->op[1];
		target = &inst->op[0];
	}

	/* The registers: bits of the data registers (bit n is fpn) and of the control registers (bit 0 fpcr, 1 fpsr, 2 fpiar). */
	data = 0;
	control = 0;
	if (list->kind == M68K_OPD_REGLIST) {
		if ((list->reglist & 0xFFFFU) != 0 || (list->reglist >> 27) != 0) {
			*message = "invalid register list";
			return -1;
		}
		data = (list->reglist >> M68K_REGLIST_FLOAT_SHIFT) & 0xFFU;
		control = (list->reglist >> M68K_REGLIST_CTRL_SHIFT) & 7U;
	} else if (list->kind == M68K_OPD_FREG) {
		status = m68k_check_fp_register(list, message);
		if (status != 0)
			return -1;
		data = 1U << list->number;
	} else if (!dynamic) {
		select = m68k_control_select(list);
		if (select == 4)
			control = 1;
		else if (select == 2)
			control = 2;
		else
			control = 4;
	}
	if (!dynamic && ((data != 0) == (control != 0))) {
		*message = "invalid register list";
		return -1;
	}

	/* The control registers: the size is a long word, and one register is the control register move. */
	if (control != 0) {
		if (control == 1)
			return m68k_encode_control_move(inst, 4, target, store, out, message);
		if (control == 2)
			return m68k_encode_control_move(inst, 2, target, store, out, message);
		if (control == 4)
			return m68k_encode_control_move(inst, 1, target, store, out, message);
		if (inst->size != M68K_SIZE_NONE && inst->size != M68K_SIZE_L) {
			*message = "invalid operand size for this instruction";
			return -1;
		}

		/* Several registers move to and from memory only. */
		allowed = M68K_EA_MOVEM_LOAD;
		if (store)
			allowed = M68K_EA_MOVEM_STORE;
		command = 0x8000U | ((control & 1U) << 12) | ((control & 2U) << 10) | ((control & 4U) << 8);
		if (store)
			command |= 0x2000U;
		m68k_put_word(out, 0);
		m68k_put_word(out, command);
		status = m68k_encode_fp_ea(out, target, allowed, M68K_SIZE_L, &field, message);
		if (status != 0)
			return -1;
		out->words[0] = (uint16_t)(0xF200U | field);
		return 0;
	}

	/* The data registers are extended precision. */
	if (inst->size != M68K_SIZE_NONE && inst->size != M68K_SIZE_X) {
		*message = "invalid operand size for this instruction";
		return -1;
	}
	allowed = M68K_EA_MOVEM_LOAD;
	if (store)
		allowed = M68K_EA_MOVEM_STORE;

	/* A predecrement address has the list reversed; a dynamic list names a data register. */
	mode = 2;
	if (target->kind == M68K_OPD_PREDEC)
		mode = 0;
	if (dynamic)
		mode |= 1U;
	list_bits = 0;
	if (dynamic) {
		if (list->number > 7) {
			*message = "bad register number";
			return -1;
		}
		list_bits = list->number << 4;
	} else if (mode == 0) {
		list_bits = data;
	} else {
		for (number = 0;
		     number < 8;
		     number++) {
			if ((data & (1U << number)) != 0)
				list_bits |= 0x80U >> number;
		}
	}
	command = 0xC000U | (mode << 11) | list_bits;
	if (store)
		command |= 0x2000U;
	m68k_put_word(out, 0);
	m68k_put_word(out, command);
	status = m68k_encode_fp_ea(out, target, allowed, M68K_SIZE_X, &field, message);
	if (status != 0)
		return -1;
	out->words[0] = (uint16_t)(0xF200U | field);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes fbcc: 1111 001 01 s and the 6-bit predicate, then a 16-bit displacement (s = 0) or a 32-bit one (s = 1).
 *
 * The program counter is the address of the instruction plus 2, as for bcc.  A target that holds a symbol is a
 * PC-relative fixup; a constant target is the distance from the start of the instruction.  There is no 8-bit form.
 *
 * Values referenced: [M68KPRM] FBcc, the instruction format and Table 3-23 for the predicates.
 */
static int
m68k_encode_fbranch(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	const struct m68k_asm_operand *target;
	int64_t displacement;
	int direct;
	int status;

	/* One operand, a target expression. */
	status = m68k_check_count(inst, 1, message);
	if (status != 0)
		return -1;
	target = &inst->op[0];
	if (target->kind != M68K_OPD_TARGET && target->kind != M68K_OPD_ABS_L) {
		*message = "the operand of a branch must be a target";
		return -1;
	}
	if (target->expr.modifier != 0) {
		*message = "relocation modifier not allowed";
		return -1;
	}
	if (inst->size != M68K_SIZE_NONE && inst->size != M68K_SIZE_W && inst->size != M68K_SIZE_L) {
		*message = "invalid operand size for this instruction";
		return -1;
	}

	/* A constant TARGET is a distance from the start of the instruction: the displacement is that less 2. */
	direct = 0;
	displacement = 0;
	if (target->kind == M68K_OPD_TARGET && !m68k_is_symbolic(&target->expr)) {
		direct = 1;
		displacement = target->expr.value - 2;
	}

	/* The 32-bit form. */
	if (inst->size == M68K_SIZE_L) {
		m68k_put_word(out, 0xF2C0U | form->param);
		if (direct) {
			if (!m68k_in_range(displacement, -2147483647 - 1, 2147483647)) {
				*message = "branch displacement out of range";
				return -1;
			}
			m68k_put_long(out, (uint64_t)displacement);
			return 0;
		}
		m68k_add_fixup(out, 2, 4, 1, M68K_RELOC_PC32, &target->expr, 0);
		m68k_put_long(out, 0);
		return 0;
	}

	/* The 16-bit form, the default. */
	m68k_put_word(out, 0xF280U | form->param);
	if (direct) {
		if (!m68k_in_range(displacement, -32768, 32767)) {
			*message = "branch displacement out of range";
			return -1;
		}
		m68k_put_word(out, (unsigned)(displacement & 0xFFFF));
		return 0;
	}
	m68k_add_fixup(out, 2, 2, 1, M68K_RELOC_PC16, &target->expr, 0);
	m68k_put_word(out, 0);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes fscc: 1111 001 001 and the effective address, then the command word with the 6-bit predicate; the
 * effective address words follow.  The destination is a byte, a data alterable place.
 *
 * Values referenced: [M68KPRM] FScc, the instruction format.
 */
static int
m68k_encode_fscc(
	const struct m68k_asm_inst *inst,
	const struct m68k_form *form,
	struct m68k_encoded *out,
	const char **message)
{
	unsigned field;
	int status;

	/* One operand, a byte. */
	status = m68k_check_count(inst, 1, message);
	if (status != 0)
		return -1;
	if (inst->size != M68K_SIZE_NONE && inst->size != M68K_SIZE_B) {
		*message = "invalid operand size for this instruction";
		return -1;
	}
	m68k_put_word(out, 0);
	m68k_put_word(out, form->param);
	status = m68k_encode_ea(out, &inst->op[0], M68K_EA_DATA_ALTERABLE, 1, &field, message);
	if (status != 0)
		return -1;
	out->words[0] = (uint16_t)(0xF240U | field);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Encodes fnop: F280 0000, which is fbf with a zero displacement ([M68KPRM] FNOP).
 */
static int
m68k_encode_fnop(
	const struct m68k_asm_inst *inst,
	struct m68k_encoded *out,
	const char **message)
{
	int status;

	/* No operand and no size. */
	status = m68k_check_count(inst, 0, message);
	if (status != 0)
		return -1;
	if (inst->size != M68K_SIZE_NONE) {
		*message = "invalid operand size for this instruction";
		return -1;
	}
	m68k_put_word(out, 0xF280U);
	m68k_put_word(out, 0);

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Folds a mnemonic to lower case into a buffer: 0, or -1 when it does not fit.
 */
static int
m68k_fold_mnemonic(
	const char *mnemonic,
	char *name,
	size_t size)
{
	size_t index;
	char letter;

	/* Copies letter by letter, folding upper case. */
	for (index = 0;
	     mnemonic[index] != '\0';
	     index++) {
		if (index + 1 >= size)
			return -1;
		letter = mnemonic[index];
		if (letter >= 'A' && letter <= 'Z')
			letter = (char)(letter - 'A' + 'a');
		name[index] = letter;
	}
	name[index] = '\0';

	/* Succeeded: the name is folded. */
	return 0;
}

/*
 * Finds the code of a condition name in a table of the integer or the floating point conditions, 1 when found and 0 when not.
 */
static int
m68k_condition_lookup(
	const struct m68k_condition_name *table,
	const char *name,
	unsigned *code)
{
	const struct m68k_condition_name *entry;
	int different;

	/* Compares the name with each condition. */
	for (entry = table;
	     entry->name != NULL;
	     entry++) {
		different = strcmp(entry->name, name);
		if (different == 0) {
			*code = entry->code;
			return 1;
		}
	}

	/* No such condition. */
	return 0;
}

/*
 * Resolves a lower case mnemonic to its form: 1 when the encoder knows it, 0 when not.
 *
 * The condition families are resolved here: b and a condition name (cond 2 to 15; bra and bsr are in the table), s and a condition name,
 * and fb and fs and a floating point condition name.
 */
static int
m68k_find_form(
	const char *name,
	struct m68k_form *form)
{
	const struct m68k_mnemonic_row *row;
	unsigned code;
	int different;
	int found;

	/* The table first: it holds bra and bsr, and the names that start with b or s but are not conditional. */
	for (row = m68k_mnemonics;
	     row->name != NULL;
	     row++) {
		different = strcmp(row->name, name);
		if (different == 0) {
			form->family = row->family;
			form->param = row->param;
			form->flags = row->flags;
			return 1;
		}
	}

	/* A conditional branch: b and a condition other than t and f, whose codes are bra and bsr. */
	if (name[0] == 'b') {
		found = m68k_condition_lookup(m68k_conditions, name + 1, &code);
		if (found && code >= 2) {
			form->family = M68K_FAMILY_BRANCH;
			form->param = code;
			form->flags = 0;
			return 1;
		}
		return 0;
	}

	/* A condition set: s and any condition. */
	if (name[0] == 's') {
		found = m68k_condition_lookup(m68k_conditions, name + 1, &code);
		if (found) {
			form->family = M68K_FAMILY_SCC;
			form->param = code;
			form->flags = 0;
			return 1;
		}
	}

	/* A floating point branch or set: fb or fs and a floating point condition name. */
	if (name[0] == 'f' && (name[1] == 'b' || name[1] == 's')) {
		found = m68k_condition_lookup(m68k_fp_conditions, name + 2, &code);
		if (found) {
			form->family = M68K_FAMILY_FBRANCH;
			if (name[1] == 's')
				form->family = M68K_FAMILY_FSCC;
			form->param = code;
			form->flags = 0;
			return 1;
		}
	}

	/* The encoder does not know the mnemonic. */
	return 0;
}

/*
 * Splits a mnemonic as the assembler core reads it (a name that may end in a size suffix such as ".l") into the
 * name and the size: 0, or -1 when the name does not fit.
 */
static int
m68k_split_mnemonic(
	const char *text,
	char *name,
	size_t capacity,
	enum m68k_size *size)
{
	size_t length;
	char letter;
	int status;

	/* Starts with no size. */
	*size = M68K_SIZE_NONE;
	length = strlen(text);

	/* A suffix is a dot and one of b, w, l, s, d, x as the last two characters. */
	if (length >= 3 && text[length - 2] == '.') {
		letter = text[length - 1];
		if (letter >= 'A' && letter <= 'Z')
			letter = (char)(letter - 'A' + 'a');
		if (letter == 'b')
			*size = M68K_SIZE_B;
		else if (letter == 'w')
			*size = M68K_SIZE_W;
		else if (letter == 'l')
			*size = M68K_SIZE_L;
		else if (letter == 's')
			*size = M68K_SIZE_S;
		else if (letter == 'd')
			*size = M68K_SIZE_D;
		else if (letter == 'x')
			*size = M68K_SIZE_X;
		if (*size != M68K_SIZE_NONE)
			length -= 2;
	}

	/* Copies the name without the suffix. */
	if (length + 1 > capacity)
		return -1;
	memcpy(name, text, length);
	name[length] = '\0';
	status = 0;

	/* Succeeded: the name and the size are split. */
	return status;
}

/*
 * Finds the register a name stands for (d0 to d7, a0 to a7, sp, fp, fp0 to fp7, fpcr, fpsr, fpiar, pc), in either case: 1 when found, 0 when not.
 *
 * "fp" is the frame pointer, the address register a6.
 */
static int
m68k_lookup_register(
	const char *text,
	size_t length,
	struct m68k_register_ref *reference)
{
	char name[8];
	size_t index;
	char letter;
	int different;

	/* A register name is short. */
	if (length == 0 || length >= sizeof(name))
		return 0;

	/* Folds the name to lower case. */
	for (index = 0;
	     index < length;
	     index++) {
		letter = text[index];
		if (letter >= 'A' && letter <= 'Z')
			letter = (char)(letter - 'A' + 'a');
		name[index] = letter;
	}
	name[length] = '\0';

	/* The data and address registers: a letter and a digit. */
	if (length == 2 && name[1] >= '0' && name[1] <= '7') {
		if (name[0] == 'd') {
			reference->kind = M68K_RK_DATA;
			reference->number = (unsigned)(name[1] - '0');
			return 1;
		}
		if (name[0] == 'a') {
			reference->kind = M68K_RK_ADDRESS;
			reference->number = (unsigned)(name[1] - '0');
			return 1;
		}
	}

	/* The floating point data registers: fp and a digit. */
	if (length == 3 && name[0] == 'f' && name[1] == 'p' && name[2] >= '0' && name[2] <= '7') {
		reference->kind = M68K_RK_FLOAT;
		reference->number = (unsigned)(name[2] - '0');
		return 1;
	}

	/* The stack pointer and the frame pointer are address registers. */
	different = strcmp(name, "sp");
	if (different == 0) {
		reference->kind = M68K_RK_ADDRESS;
		reference->number = 7;
		return 1;
	}
	different = strcmp(name, "fp");
	if (different == 0) {
		reference->kind = M68K_RK_ADDRESS;
		reference->number = 6;
		return 1;
	}

	/* The floating point control, status and instruction address registers, numbered as the bits of a register list. */
	different = strcmp(name, "fpcr");
	if (different == 0) {
		reference->kind = M68K_RK_FPCR;
		reference->number = 0;
		return 1;
	}
	different = strcmp(name, "fpsr");
	if (different == 0) {
		reference->kind = M68K_RK_FPSR;
		reference->number = 1;
		return 1;
	}
	different = strcmp(name, "fpiar");
	if (different == 0) {
		reference->kind = M68K_RK_FPIAR;
		reference->number = 2;
		return 1;
	}

	/* The program counter. */
	different = strcmp(name, "pc");
	if (different == 0) {
		reference->kind = M68K_RK_PC;
		reference->number = 0;
		return 1;
	}

	/* The name is no register. */
	return 0;
}

/*
 * Reads a register, written with its '%': 1 and the register when one is next, 0 (nothing consumed) when not.  A name
 * without '%' is a symbol, not a register, even when it is spelled like one.
 */
static int
m68k_try_register(
	struct as_lexer *lex,
	struct m68k_register_ref *reference)
{
	struct as_lexer saved;
	struct as_token token;
	int found;
	int status;

	/* Remembers where the operand starts, to give the tokens back when no register follows. */
	saved = *lex;
	status = as_lex_next(lex, &token);
	if (status != 0) {
		*lex = saved;
		return 0;
	}

	/* A '%' must be followed by the name of a register. */
	if (token.kind == AS_TOK_PUNCT && token.punct == '%') {
		status = as_lex_next(lex, &token);
		if (status != 0 || token.kind != AS_TOK_NAME) {
			*lex = saved;
			return 0;
		}
		found = m68k_lookup_register(token.text, token.length, reference);
		if (!found) {
			*lex = saved;
			return 0;
		}
		return 1;
	}

	/* No '%': no register, whatever the name is.  Gives the token back. */
	*lex = saved;
	return 0;
}

/*
 * Parses a register list whose first register has been read: d0-d3/a2/fp0-fp1.  A range runs within one register file.
 */
static int
m68k_parse_reglist(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct m68k_register_ref *first,
	struct m68k_asm_operand *operand)
{
	struct m68k_register_ref low;
	struct m68k_register_ref high;
	uint32_t mask;
	unsigned shift;
	unsigned number;
	int accepted;
	int found;

	/* The first register starts the first range. */
	low = *first;
	mask = 0;
	for (;;) {
		if (low.kind != M68K_RK_DATA && low.kind != M68K_RK_ADDRESS && low.kind != M68K_RK_FLOAT &&
		    low.kind != M68K_RK_FPCR && low.kind != M68K_RK_FPSR && low.kind != M68K_RK_FPIAR) {
			zc_error(as_diag(ctx), as_location(ctx), "invalid register in a register list");
			return -1;
		}

		/* A range goes on to a register of the same file with a number that is not lower; a control register has no range. */
		high = low;
		accepted = as_lex_accept(lex, '-');
		if (accepted) {
			found = m68k_try_register(lex, &high);
			if (!found || high.kind != low.kind || high.number < low.number ||
			    low.kind == M68K_RK_FPCR || low.kind == M68K_RK_FPSR || low.kind == M68K_RK_FPIAR) {
				zc_error(as_diag(ctx), as_location(ctx), "bad register range");
				return -1;
			}
		}

		/* Sets the bits of the range: d0-d7 are bits 0 to 7, a0-a7 8 to 15, fp0-fp7 16 to 23, fpcr, fpsr and fpiar 24 to 26. */
		shift = M68K_REGLIST_DATA_SHIFT;
		if (low.kind == M68K_RK_ADDRESS)
			shift = M68K_REGLIST_ADDR_SHIFT;
		else if (low.kind == M68K_RK_FLOAT)
			shift = M68K_REGLIST_FLOAT_SHIFT;
		else if (low.kind != M68K_RK_DATA)
			shift = M68K_REGLIST_CTRL_SHIFT;
		for (number = low.number;
		     number <= high.number;
		     number++)
			mask |= (uint32_t)1 << (shift + number);

		/* Another range follows a '/'. */
		accepted = as_lex_accept(lex, '/');
		if (!accepted)
			break;
		found = m68k_try_register(lex, &low);
		if (!found) {
			zc_error(as_diag(ctx), as_location(ctx), "expected a register after '/'");
			return -1;
		}
	}

	/* Succeeded: the list is parsed. */
	operand->kind = M68K_OPD_REGLIST;
	operand->reglist = mask;
	return 0;
}

/*
 * Parses what follows a register at the start of an operand: a register pair, a register list, or the register alone.
 */
static int
m68k_parse_register_operand(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct m68k_register_ref *reference,
	struct m68k_asm_operand *operand)
{
	struct m68k_register_ref second;
	struct as_token token;
	int accepted;
	int found;
	int status;

	/* A '-' or '/' after a data, address or floating point register makes a list. */
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return -1;
	if (reference->kind == M68K_RK_DATA || reference->kind == M68K_RK_ADDRESS || reference->kind == M68K_RK_FLOAT) {
		if (token.kind == AS_TOK_PUNCT && (token.punct == '-' || token.punct == '/')) {
			status = m68k_parse_reglist(ctx, lex, reference, operand);
			if (status != 0)
				return -1;
			return 0;
		}
	}

	/* A '/' after a control register makes a list of control registers. */
	if (reference->kind == M68K_RK_FPCR || reference->kind == M68K_RK_FPSR || reference->kind == M68K_RK_FPIAR) {
		if (token.kind == AS_TOK_PUNCT && token.punct == '/') {
			status = m68k_parse_reglist(ctx, lex, reference, operand);
			if (status != 0)
				return -1;
			return 0;
		}
	}

	/* A ':' after a data register makes a register pair. */
	if (reference->kind == M68K_RK_DATA) {
		accepted = as_lex_accept(lex, ':');
		if (accepted) {
			found = m68k_try_register(lex, &second);
			if (!found || second.kind != M68K_RK_DATA) {
				zc_error(as_diag(ctx), as_location(ctx), "expected a data register after ':'");
				return -1;
			}
			operand->kind = M68K_OPD_DPAIR;
			operand->number = reference->number;
			operand->index_reg = second.number;
			return 0;
		}
	}

	/* A ':' after a floating point register makes the pair of fsincos. */
	if (reference->kind == M68K_RK_FLOAT) {
		accepted = as_lex_accept(lex, ':');
		if (accepted) {
			found = m68k_try_register(lex, &second);
			if (!found || second.kind != M68K_RK_FLOAT) {
				zc_error(as_diag(ctx), as_location(ctx), "expected a floating point register after ':'");
				return -1;
			}
			operand->kind = M68K_OPD_FPAIR;
			operand->number = reference->number;
			operand->index_reg = second.number;
			return 0;
		}
	}

	/* A register alone. */
	operand->number = reference->number;
	switch (reference->kind) {
	case M68K_RK_DATA:
		operand->kind = M68K_OPD_DREG;
		return 0;

	case M68K_RK_ADDRESS:
		operand->kind = M68K_OPD_AREG;
		return 0;

	case M68K_RK_FLOAT:
		operand->kind = M68K_OPD_FREG;
		return 0;

	case M68K_RK_FPCR:
		operand->kind = M68K_OPD_FPCR;
		return 0;

	case M68K_RK_FPSR:
		operand->kind = M68K_OPD_FPSR;
		operand->number = 0;
		return 0;

	case M68K_RK_FPIAR:
		operand->kind = M68K_OPD_FPIAR;
		operand->number = 0;
		return 0;

	default:
		break;
	}

	/* The program counter is a base register only inside parentheses. */
	zc_error(as_diag(ctx), as_location(ctx), "the program counter is not an operand by itself");
	return -1;
}

/*
 * Parses an index register: %dN or %aN, its size ".w" or ".l", and an optional "*scale".
 */
static int
m68k_parse_index(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct m68k_asm_operand *operand)
{
	struct m68k_register_ref reference;
	struct as_token token;
	size_t name_length;
	size_t dot;
	int accepted;
	int found;
	int status;

	/* The register is written with its '%', followed by its size in the same word: %d1.l. */
	accepted = as_lex_accept(lex, '%');
	if (!accepted) {
		zc_error(as_diag(ctx), as_location(ctx), "expected an index register");
		return -1;
	}
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_NAME) {
		zc_error(as_diag(ctx), as_location(ctx), "expected an index register");
		return -1;
	}
	name_length = token.length;
	for (dot = 0;
	     dot < name_length;
	     dot++) {
		if (token.text[dot] == '.')
			break;
	}
	found = m68k_lookup_register(token.text, dot, &reference);
	if (!found || (reference.kind != M68K_RK_DATA && reference.kind != M68K_RK_ADDRESS)) {
		zc_error(as_diag(ctx), as_location(ctx), "the index must be a data or address register");
		return -1;
	}
	operand->index_reg = reference.number;
	if (reference.kind == M68K_RK_ADDRESS)
		operand->index_reg += 8;

	/* The size after the dot is w or l.  A size left out is refused: assemblers disagree on the default. */
	if (dot >= name_length) {
		zc_error(as_diag(ctx), as_location(ctx), "the index size (.w or .l) must be written");
		return -1;
	}
	if (name_length - dot == 2 && (token.text[dot + 1] == 'l' || token.text[dot + 1] == 'L')) {
		operand->index_size = 4;
	} else if (name_length - dot == 2 && (token.text[dot + 1] == 'w' || token.text[dot + 1] == 'W')) {
		operand->index_size = 2;
	} else {
		zc_error(as_diag(ctx), as_location(ctx), "the index size must be .w or .l");
		return -1;
	}

	/* The scale after '*': 1, 2, 4 or 8, and 1 when none is written. */
	operand->scale = 1;
	accepted = as_lex_accept(lex, '*');
	if (accepted) {
		status = as_lex_next(lex, &token);
		if (status != 0)
			return -1;
		if (token.kind != AS_TOK_NUMBER || (token.number != 1 && token.number != 2 && token.number != 4 && token.number != 8)) {
			zc_error(as_diag(ctx), as_location(ctx), "the scale must be 1, 2, 4 or 8");
			return -1;
		}
		operand->scale = (unsigned)token.number;
	}

	/* Succeeded: the index is parsed. */
	return 0;
}

/*
 * Parses the part of a memory operand after the displacement and its first separator: the base register, an
 * optional index, and the ')'.  Sets the kind: base (An), PC, with or without an index.
 */
static int
m68k_parse_base_tail(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct m68k_asm_operand *operand)
{
	struct m68k_register_ref base;
	int has_index;
	int accepted;
	int found;
	int status;

	/* The base register is an address register or the program counter. */
	found = m68k_try_register(lex, &base);
	if (!found || (base.kind != M68K_RK_ADDRESS && base.kind != M68K_RK_PC)) {
		zc_error(as_diag(ctx), as_location(ctx), "expected an address register or %%pc");
		return -1;
	}
	operand->number = base.number;

	/* An index follows a comma. */
	has_index = 0;
	accepted = as_lex_accept(lex, ',');
	if (accepted) {
		status = m68k_parse_index(ctx, lex, operand);
		if (status != 0)
			return -1;
		has_index = 1;
	}

	/* The closing parenthesis. */
	accepted = as_lex_accept(lex, ')');
	if (!accepted) {
		zc_error(as_diag(ctx), as_location(ctx), "expected ')' in the memory operand");
		return -1;
	}

	/* The kind follows the base and the index. */
	if (base.kind == M68K_RK_PC) {
		operand->number = 0;
		if (has_index)
			operand->kind = M68K_OPD_PC_INDEX;
		else
			operand->kind = M68K_OPD_PC_DISP;
	} else if (has_index) {
		operand->kind = M68K_OPD_INDEX;
	} else {
		operand->kind = M68K_OPD_DISP;
	}

	/* Succeeded: the memory operand is parsed. */
	return 0;
}

/*
 * Parses an operand that begins with '(': (An), (An)+, (An,Xn), (PC), (PC,Xn), (disp,An), (disp,An,Xn), (disp,PC...), or a
 * parenthesized expression.
 */
static int
m68k_parse_parenthesis(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct m68k_asm_operand *operand)
{
	struct m68k_register_ref base;
	struct as_lexer saved;
	struct as_token token;
	int has_index;
	int accepted;
	int found;
	int status;

	/* Takes the '(' and looks at what follows. */
	saved = *lex;
	as_lex_next(lex, &token);
	found = m68k_try_register(lex, &base);

	/* A register first: the displacement is 0. */
	if (found) {
		if (base.kind != M68K_RK_ADDRESS && base.kind != M68K_RK_PC) {
			zc_error(as_diag(ctx), as_location(ctx), "expected an address register or %%pc");
			return -1;
		}
		operand->number = base.number;

		/* An index follows a comma. */
		has_index = 0;
		accepted = as_lex_accept(lex, ',');
		if (accepted) {
			status = m68k_parse_index(ctx, lex, operand);
			if (status != 0)
				return -1;
			has_index = 1;
		}
		accepted = as_lex_accept(lex, ')');
		if (!accepted) {
			zc_error(as_diag(ctx), as_location(ctx), "expected ')' in the memory operand");
			return -1;
		}

		/* The program counter as the base. */
		if (base.kind == M68K_RK_PC) {
			operand->number = 0;
			operand->expr.is_constant = 1;
			if (has_index)
				operand->kind = M68K_OPD_PC_INDEX;
			else
				operand->kind = M68K_OPD_PC_DISP;
			return 0;
		}

		/* An address register with an index. */
		if (has_index) {
			operand->kind = M68K_OPD_INDEX;
			operand->expr.is_constant = 1;
			return 0;
		}

		/* An address register alone, postincremented when a '+' follows. */
		operand->kind = M68K_OPD_IND;
		accepted = as_lex_accept(lex, '+');
		if (accepted)
			operand->kind = M68K_OPD_POSTINC;
		return 0;
	}

	/* An expression first: (disp,An...) when a comma follows it, else a parenthesized expression. */
	status = as_parse_expr(ctx, lex, &operand->expr);
	if (status != 0)
		return -1;
	accepted = as_lex_accept(lex, ',');
	if (accepted) {
		status = m68k_parse_base_tail(ctx, lex, operand);
		if (status != 0)
			return -1;
		return 0;
	}

	/* No comma: it was a parenthesized expression, an absolute address. */
	*lex = saved;
	memset(operand, 0, sizeof(*operand));
	status = m68k_parse_expression_operand(ctx, lex, operand);
	if (status != 0)
		return -1;

	/* Succeeded: the operand is parsed. */
	return 0;
}

/*
 * Parses an operand that is an expression: expr(An), expr(An,Xn), expr(PC), expr(PC,Xn), expr:w, expr:l, or expr alone.
 */
static int
m68k_parse_expression_operand(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct m68k_asm_operand *operand)
{
	struct as_token token;
	int accepted;
	int status;

	/* The expression. */
	status = as_parse_expr(ctx, lex, &operand->expr);
	if (status != 0)
		return -1;

	/* A '(' after it opens the base register: the expression is the displacement. */
	accepted = as_lex_accept(lex, '(');
	if (accepted) {
		status = m68k_parse_base_tail(ctx, lex, operand);
		if (status != 0)
			return -1;
		return 0;
	}

	/* ":w" is a 16-bit absolute address and ":l" a 32-bit one. */
	operand->kind = M68K_OPD_ABS_L;
	accepted = as_lex_accept(lex, ':');
	if (accepted) {
		status = as_lex_next(lex, &token);
		if (status != 0)
			return -1;
		if (token.kind == AS_TOK_NAME && token.length == 1 && (token.text[0] == 'w' || token.text[0] == 'W')) {
			operand->kind = M68K_OPD_ABS_W;
			return 0;
		}
		if (token.kind == AS_TOK_NAME && token.length == 1 && (token.text[0] == 'l' || token.text[0] == 'L')) {
			operand->kind = M68K_OPD_ABS_L;
			return 0;
		}
		zc_error(as_diag(ctx), as_location(ctx), "expected 'w' or 'l' after ':'");
		return -1;
	}

	/* Succeeded: a bare expression is an absolute long address. */
	return 0;
}

/*
 * Appends a piece of text, keeping the text terminated: 0, or -1 when it does not fit.
 */
static int
m68k_text_append(
	char *text,
	size_t size,
	size_t *used,
	const char *piece)
{
	size_t length;

	/* The piece and the terminating NUL must fit. */
	length = strlen(piece);
	if (*used + length + 1 > size)
		return -1;

	/* Copies the piece, with its NUL. */
	memcpy(text + *used, piece, length + 1);
	*used += length;

	/* Succeeded: the piece is in the text. */
	return 0;
}

/*
 * Appends a signed decimal number: 0, or -1 when it does not fit.
 */
static int
m68k_format_number(
	char *text,
	size_t size,
	size_t *used,
	int64_t value)
{
	char digits[32];
	int status;

	/* Writes the number, with a minus sign for a negative one. */
	sprintf(digits, "%ld", (long)value);
	status = m68k_text_append(text, size, used, digits);
	if (status != 0)
		return -1;

	/* Succeeded: the number is in the text. */
	return 0;
}

/*
 * Reads a number as a signed value of bytes bytes, which drops the bits above: the way the canonical text writes an immediate.
 */
static int64_t
m68k_wrap_signed(
	int64_t value,
	unsigned bytes)
{
	uint64_t bits;
	uint64_t sign;

	/* A size of 0 keeps the value as it is. */
	if (bytes == 0 || bytes >= 8)
		return value;

	/* Keeps the low bits and sign-extends them. */
	bits = (uint64_t)value & (((uint64_t)1 << (bytes * 8U)) - 1U);
	sign = (uint64_t)1 << (bytes * 8U - 1U);
	if ((bits & sign) != 0)
		return (int64_t)bits - (int64_t)((uint64_t)1 << (bytes * 8U));

	/* A value with the sign bit clear is itself. */
	return (int64_t)bits;
}

/*
 * Appends an expression: a number (wrapped to a signed value of wrap bytes), or sym<id> with +N or -N.
 */
static int
m68k_format_expression(
	char *text,
	size_t size,
	size_t *used,
	const struct as_expr *expr,
	unsigned wrap)
{
	char digits[32];
	int status;

	/* A constant is its number. */
	if (!m68k_is_symbolic(expr)) {
		status = m68k_format_number(text, size, used, m68k_wrap_signed(expr->value, wrap));
		if (status != 0)
			return -1;
		return 0;
	}

	/* A symbol is written by its number, and so is a symbol subtracted. */
	if (expr->symbol != 0) {
		sprintf(digits, "sym%lu", (unsigned long)expr->symbol);
		status = m68k_text_append(text, size, used, digits);
		if (status != 0)
			return -1;
	}
	if (expr->minus_symbol != 0) {
		sprintf(digits, "-sym%lu", (unsigned long)expr->minus_symbol);
		status = m68k_text_append(text, size, used, digits);
		if (status != 0)
			return -1;
	}

	/* The constant part follows with its sign. */
	if (expr->value > 0) {
		status = m68k_text_append(text, size, used, "+");
		if (status != 0)
			return -1;
	}
	if (expr->value != 0) {
		status = m68k_format_number(text, size, used, expr->value);
		if (status != 0)
			return -1;
	}

	/* Succeeded: the expression is in the text. */
	return 0;
}

/*
 * Appends a register as the canonical text writes it: %d3, %a2, %sp, %fp1, %fpcr.
 */
static int
m68k_format_register(
	char *text,
	size_t size,
	size_t *used,
	enum m68k_register_kind kind,
	unsigned number)
{
	char name[16];
	int status;

	/* The name of the register. */
	if (kind == M68K_RK_DATA) {
		sprintf(name, "%%d%u", number);
	} else if (kind == M68K_RK_ADDRESS) {
		if (number == 7)
			sprintf(name, "%%sp");
		else
			sprintf(name, "%%a%u", number);
	} else if (kind == M68K_RK_FLOAT) {
		sprintf(name, "%%fp%u", number);
	} else if (kind == M68K_RK_FPCR) {
		sprintf(name, "%%fpcr");
	} else if (kind == M68K_RK_FPSR) {
		sprintf(name, "%%fpsr");
	} else if (kind == M68K_RK_FPIAR) {
		sprintf(name, "%%fpiar");
	} else {
		sprintf(name, "%%pc");
	}
	status = m68k_text_append(text, size, used, name);
	if (status != 0)
		return -1;

	/* Succeeded: the register is in the text. */
	return 0;
}

/*
 * Appends the index part of an indexed operand: ,%d1.l*4.
 */
static int
m68k_format_index(
	char *text,
	size_t size,
	size_t *used,
	const struct m68k_asm_operand *operand)
{
	char piece[16];
	int status;

	/* The register, with its file, the size and the scale. */
	status = m68k_text_append(text, size, used, ",");
	if (status != 0)
		return -1;
	if (operand->index_reg >= 8)
		status = m68k_format_register(text, size, used, M68K_RK_ADDRESS, operand->index_reg - 8);
	else
		status = m68k_format_register(text, size, used, M68K_RK_DATA, operand->index_reg);
	if (status != 0)
		return -1;
	if (operand->index_size == 4)
		sprintf(piece, ".l*%u", operand->scale);
	else
		sprintf(piece, ".w*%u", operand->scale);
	status = m68k_text_append(text, size, used, piece);
	if (status != 0)
		return -1;

	/* Succeeded: the index is in the text. */
	return 0;
}

/*
 * Appends a register list: ranges of two or more neighbours of one file, separated by '/'; the control registers come last, each alone.
 */
static int
m68k_format_reglist(
	char *text,
	size_t size,
	size_t *used,
	uint32_t mask)
{
	enum m68k_register_kind kind;
	unsigned file;
	unsigned base_shift;
	unsigned number;
	unsigned last;
	int first;
	int status;

	/* Walks the three register files in order. */
	first = 1;
	for (file = 0;
	     file < 3;
	     file++) {
		kind = M68K_RK_DATA;
		base_shift = M68K_REGLIST_DATA_SHIFT;
		if (file == 1) {
			kind = M68K_RK_ADDRESS;
			base_shift = M68K_REGLIST_ADDR_SHIFT;
		} else if (file == 2) {
			kind = M68K_RK_FLOAT;
			base_shift = M68K_REGLIST_FLOAT_SHIFT;
		}

		/* Finds each run of set bits in the file. */
		number = 0;
		while (number < 8) {
			if ((mask & ((uint32_t)1 << (base_shift + number))) == 0) {
				number++;
				continue;
			}
			last = number;
			while (last + 1 < 8 && (mask & ((uint32_t)1 << (base_shift + last + 1))) != 0)
				last++;

			/* A run of one register is written alone; a longer run is a range. */
			if (!first) {
				status = m68k_text_append(text, size, used, "/");
				if (status != 0)
					return -1;
			}
			first = 0;
			status = m68k_format_register(text, size, used, kind, number);
			if (status != 0)
				return -1;
			if (last > number) {
				status = m68k_text_append(text, size, used, "-");
				if (status != 0)
					return -1;
				status = m68k_format_register(text, size, used, kind, last);
				if (status != 0)
					return -1;
			}
			number = last + 1;
		}
	}

	/* The control registers follow, each written alone in the order fpcr, fpsr, fpiar. */
	for (number = 0;
	     number < 3;
	     number++) {
		if ((mask & ((uint32_t)1 << (M68K_REGLIST_CTRL_SHIFT + number))) == 0)
			continue;
		if (!first) {
			status = m68k_text_append(text, size, used, "/");
			if (status != 0)
				return -1;
		}
		first = 0;
		kind = M68K_RK_FPCR;
		if (number == 1)
			kind = M68K_RK_FPSR;
		else if (number == 2)
			kind = M68K_RK_FPIAR;
		status = m68k_format_register(text, size, used, kind, 0);
		if (status != 0)
			return -1;
	}

	/* Succeeded: the list is in the text. */
	return 0;
}

/*
 * Appends the bits of a floating point immediate as 0x and lower case hex digits: 8 digits for single precision, 16 for
 * double and 24 for extended (an expression holds 64 bits, so the high digits of an extended value are 0).
 */
static int
m68k_format_raw_bits(
	char *text,
	size_t size,
	size_t *used,
	int64_t value,
	unsigned raw_bytes)
{
	char digits[40];
	unsigned long high;
	unsigned long low;
	int status;

	/* The value as two halves of 32 bits, so that no type wider than long is formatted. */
	high = (unsigned long)(((uint64_t)value >> 32) & 0xFFFFFFFFUL);
	low = (unsigned long)((uint64_t)value & 0xFFFFFFFFUL);
	if (raw_bytes == 4)
		sprintf(digits, "0x%08lx", low);
	else if (raw_bytes == 8)
		sprintf(digits, "0x%08lx%08lx", high, low);
	else
		sprintf(digits, "0x00000000%08lx%08lx", high, low);
	status = m68k_text_append(text, size, used, digits);
	if (status != 0)
		return -1;

	/* Succeeded: the bits are in the text. */
	return 0;
}

/*
 * Appends one operand in its canonical text.  wrap is the operand size in bytes that an immediate, a 16-bit or a
 * 32-bit address is read as a signed number of; 0 leaves a number as it is.  raw_bytes is the size of a floating
 * point immediate that is written as its bits (4, 8 or 12 bytes), and 0 for any other immediate.
 */
static int
m68k_format_operand(
	const struct m68k_asm_operand *operand,
	unsigned wrap,
	unsigned raw_bytes,
	char *text,
	size_t size,
	size_t *used)
{
	char piece[32];
	int64_t distance;
	int status;

	/* Each kind has its own spelling. */
	switch (operand->kind) {
	case M68K_OPD_DREG:
		return m68k_format_register(text, size, used, M68K_RK_DATA, operand->number);

	case M68K_OPD_AREG:
		return m68k_format_register(text, size, used, M68K_RK_ADDRESS, operand->number);

	case M68K_OPD_FREG:
		return m68k_format_register(text, size, used, M68K_RK_FLOAT, operand->number);

	case M68K_OPD_FPCR:
		return m68k_format_register(text, size, used, M68K_RK_FPCR, 0);

	case M68K_OPD_FPSR:
		return m68k_format_register(text, size, used, M68K_RK_FPSR, 0);

	case M68K_OPD_FPIAR:
		return m68k_format_register(text, size, used, M68K_RK_FPIAR, 0);

	case M68K_OPD_FPAIR:
		status = m68k_format_register(text, size, used, M68K_RK_FLOAT, operand->number);
		if (status != 0)
			return -1;
		status = m68k_text_append(text, size, used, ":");
		if (status != 0)
			return -1;
		status = m68k_format_register(text, size, used, M68K_RK_FLOAT, operand->index_reg);
		if (status != 0)
			return -1;
		return 0;

	case M68K_OPD_DPAIR:
		status = m68k_format_register(text, size, used, M68K_RK_DATA, operand->number);
		if (status != 0)
			return -1;
		status = m68k_text_append(text, size, used, ":");
		if (status != 0)
			return -1;
		status = m68k_format_register(text, size, used, M68K_RK_DATA, operand->index_reg);
		if (status != 0)
			return -1;
		return 0;

	case M68K_OPD_IMM:
		status = m68k_text_append(text, size, used, "#");
		if (status != 0)
			return -1;
		if (raw_bytes != 0) {
			status = m68k_format_raw_bits(text, size, used, operand->expr.value, raw_bytes);
			if (status != 0)
				return -1;
			return 0;
		}
		status = m68k_format_expression(text, size, used, &operand->expr, wrap);
		if (status != 0)
			return -1;
		return 0;

	case M68K_OPD_REGLIST:
		return m68k_format_reglist(text, size, used, operand->reglist);

	case M68K_OPD_IND:
	case M68K_OPD_POSTINC:
	case M68K_OPD_PREDEC:
		if (operand->kind == M68K_OPD_PREDEC)
			status = m68k_text_append(text, size, used, "-(");
		else
			status = m68k_text_append(text, size, used, "(");
		if (status != 0)
			return -1;
		status = m68k_format_register(text, size, used, M68K_RK_ADDRESS, operand->number);
		if (status != 0)
			return -1;
		if (operand->kind == M68K_OPD_POSTINC)
			status = m68k_text_append(text, size, used, ")+");
		else
			status = m68k_text_append(text, size, used, ")");
		if (status != 0)
			return -1;
		return 0;

	case M68K_OPD_DISP:
	case M68K_OPD_PC_DISP:
		status = m68k_format_expression(text, size, used, &operand->expr, 0);
		if (status != 0)
			return -1;
		status = m68k_text_append(text, size, used, "(");
		if (status != 0)
			return -1;
		if (operand->kind == M68K_OPD_PC_DISP)
			status = m68k_format_register(text, size, used, M68K_RK_PC, 0);
		else
			status = m68k_format_register(text, size, used, M68K_RK_ADDRESS, operand->number);
		if (status != 0)
			return -1;
		status = m68k_text_append(text, size, used, ")");
		if (status != 0)
			return -1;
		return 0;

	case M68K_OPD_INDEX:
	case M68K_OPD_PC_INDEX:
		status = m68k_text_append(text, size, used, "(");
		if (status != 0)
			return -1;
		status = m68k_format_expression(text, size, used, &operand->expr, 0);
		if (status != 0)
			return -1;
		status = m68k_text_append(text, size, used, ",");
		if (status != 0)
			return -1;
		if (operand->kind == M68K_OPD_PC_INDEX)
			status = m68k_format_register(text, size, used, M68K_RK_PC, 0);
		else
			status = m68k_format_register(text, size, used, M68K_RK_ADDRESS, operand->number);
		if (status != 0)
			return -1;
		status = m68k_format_index(text, size, used, operand);
		if (status != 0)
			return -1;
		status = m68k_text_append(text, size, used, ")");
		if (status != 0)
			return -1;
		return 0;

	case M68K_OPD_ABS_W:
		status = m68k_format_expression(text, size, used, &operand->expr, 2);
		if (status != 0)
			return -1;
		status = m68k_text_append(text, size, used, ":w");
		if (status != 0)
			return -1;
		return 0;

	case M68K_OPD_ABS_L:
		status = m68k_format_expression(text, size, used, &operand->expr, 4);
		if (status != 0)
			return -1;
		return 0;

	case M68K_OPD_TARGET:
		if (m68k_is_symbolic(&operand->expr)) {
			status = m68k_format_expression(text, size, used, &operand->expr, 0);
			if (status != 0)
				return -1;
			return 0;
		}

		/* A constant target is the distance from the start of the instruction. */
		distance = operand->expr.value;
		if (distance < 0)
			sprintf(piece, ".-%ld", (long)(-distance));
		else
			sprintf(piece, ".+%ld", (long)distance);
		status = m68k_text_append(text, size, used, piece);
		if (status != 0)
			return -1;
		return 0;

	default:
		break;
	}

	/* An empty or unknown operand has no text. */
	return -1;
}

/*
 * Finds how the canonical text writes the size of an instruction: the suffix (".l" or "", always one for a branch) and
 * the size in bytes that its immediate values are read as (0 when it has none), and the size of a floating point
 * immediate written as bits (0 when it is written as a number).
 */
static void
m68k_format_size(
	const struct m68k_asm_inst *inst,
	const char **suffix,
	unsigned *bytes,
	unsigned *raw_bytes)
{
	struct m68k_form form;
	char name[M68K_MNEMONIC_SIZE];
	enum m68k_size size;
	unsigned index;
	int found;
	int status;

	/* An instruction the encoder does not know keeps the suffix it was given. */
	*suffix = "";
	*bytes = 0;
	*raw_bytes = 0;
	size = inst->size;
	status = m68k_fold_mnemonic(inst->mnemonic, name, sizeof(name));
	found = 0;
	if (status == 0)
		found = m68k_find_form(name, &form);
	if (!found) {
		m68k_size_text(size, suffix, bytes);
		return;
	}

	/* Takes the size an instruction has when no suffix is written. */
	switch (form.family) {
	case M68K_FAMILY_MOVE:
	case M68K_FAMILY_MOVEA:
	case M68K_FAMILY_UNARY:
	case M68K_FAMILY_TST:
	case M68K_FAMILY_ARITH:
	case M68K_FAMILY_EOR:
	case M68K_FAMILY_CMP:
	case M68K_FAMILY_ADDRESS:
	case M68K_FAMILY_IMMEDIATE:
	case M68K_FAMILY_QUICK:
	case M68K_FAMILY_EXTENDED:
	case M68K_FAMILY_SHIFT:
	case M68K_FAMILY_MOVEM:
	case M68K_FAMILY_LINK:
	case M68K_FAMILY_CAS:
		if (size == M68K_SIZE_NONE)
			size = M68K_SIZE_W;
		m68k_size_text(size, suffix, bytes);
		return;

	case M68K_FAMILY_MULDIV:
		if (size == M68K_SIZE_NONE) {
			size = M68K_SIZE_W;
			if ((form.flags & M68K_F_LONG_ONLY) != 0)
				size = M68K_SIZE_L;
		}
		m68k_size_text(size, suffix, bytes);
		return;

	case M68K_FAMILY_EXT:
		if (size == M68K_SIZE_NONE) {
			size = M68K_SIZE_W;
			if (form.param == 1)
				size = M68K_SIZE_L;
		}
		m68k_size_text(size, suffix, bytes);
		return;

	case M68K_FAMILY_FARITH:
	case M68K_FAMILY_FTST:
	case M68K_FAMILY_FSINCOS:
		if (size == M68K_SIZE_NONE)
			size = M68K_SIZE_X;
		m68k_size_text(size, suffix, bytes);
		*raw_bytes = m68k_fp_raw_bytes(size);
		return;

	case M68K_FAMILY_FMOVECR:
		*suffix = ".x";
		return;

	case M68K_FAMILY_FMOVE:
	case M68K_FAMILY_FMOVEM:
		if (size == M68K_SIZE_NONE) {
			size = M68K_SIZE_X;
			for (index = 0;
			     index < inst->operand_count;
			     index++) {
				if (m68k_format_control_operand(&inst->op[index]))
					size = M68K_SIZE_L;
			}
		}
		m68k_size_text(size, suffix, bytes);
		*raw_bytes = m68k_fp_raw_bytes(size);
		return;

	case M68K_FAMILY_FBRANCH:
	case M68K_FAMILY_BRANCH:
		if (size == M68K_SIZE_B || size == M68K_SIZE_S) {
			*suffix = ".s";
			return;
		}
		*suffix = ".w";
		if (size == M68K_SIZE_L)
			*suffix = ".l";
		return;

	default:
		break;
	}

	/* The other instructions are written without a suffix. */
}

/*
 * Gives the size in bytes of a floating point immediate written as bits: 4 for single, 8 for double, 12 for extended,
 * and 0 for the integer sizes and no size.
 */
static unsigned
m68k_fp_raw_bytes(
	enum m68k_size size)
{
	/* The sizes of the real formats. */
	if (size == M68K_SIZE_S)
		return 4;
	if (size == M68K_SIZE_D)
		return 8;
	if (size == M68K_SIZE_X)
		return 12;

	/* An integer size is written as a number. */
	return 0;
}

/*
 * Tells whether an operand holds a floating point control register: the register itself or a list that has one.
 */
static int
m68k_format_control_operand(
	const struct m68k_asm_operand *operand)
{
	/* One control register. */
	if (operand->kind == M68K_OPD_FPCR || operand->kind == M68K_OPD_FPSR || operand->kind == M68K_OPD_FPIAR)
		return 1;

	/* A list with a control register in it. */
	if (operand->kind == M68K_OPD_REGLIST && ((operand->reglist >> M68K_REGLIST_CTRL_SHIFT) & 7U) != 0)
		return 1;

	/* Any other operand. */
	return 0;
}

/*
 * Gives the suffix text and the size in bytes of an operand size.
 */
static void
m68k_size_text(
	enum m68k_size size,
	const char **suffix,
	unsigned *bytes)
{
	/* Each size has its suffix; only the integer sizes have a byte count. */
	*suffix = "";
	*bytes = 0;
	switch (size) {
	case M68K_SIZE_B:
		*suffix = ".b";
		*bytes = 1;
		break;

	case M68K_SIZE_W:
		*suffix = ".w";
		*bytes = 2;
		break;

	case M68K_SIZE_L:
		*suffix = ".l";
		*bytes = 4;
		break;

	case M68K_SIZE_S:
		*suffix = ".s";
		break;

	case M68K_SIZE_D:
		*suffix = ".d";
		break;

	case M68K_SIZE_X:
		*suffix = ".x";
		break;

	default:
		break;
	}
}
