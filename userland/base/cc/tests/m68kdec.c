/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The independent m68k decoder of the tests, written from the programmer's
 * reference manual without reading the encoder.
 *
 * The decoder follows the operation code map of the manual: the first word
 * of an instruction is matched against rows of a table keyed by the bits the
 * instruction format fixes (a value and a mask), and the matching row names
 * how the remaining fields are read.  The table is keyed by opcode bits,
 * where the encoder's table is keyed by mnemonic, so that a slip copied
 * between the two is unlikely.  Words are big endian.
 *
 * An instruction is decoded to one canonical text (see m68kdec.h): the
 * mnemonic with a size suffix where the instruction has a size, the operands
 * source first, a memory operand in the Motorola addressing syntax with the
 * registers written with a percent sign, a branch target as .+N or .-N from
 * the start of the instruction.
 *
 * What is refused: instructions outside the subset (the privileged
 * instructions, the immediate operations on the condition code register and
 * the status register, movep, chk, cas2, moves, bit fields, the decimal
 * instructions, exg, cmpm, tas, the memory indirect forms of the full
 * extension word and the suppressed base register, packed decimal operands,
 * every coprocessor other than the floating-point unit and its save,
 * restore, dbcc and trapcc instructions), a field the instruction format
 * leaves reserved (a byte immediate whose high byte is not zero, a nonzero
 * unused bit of an extension word), an addressing mode the instruction does
 * not allow, and a byte string that ends inside an instruction.
 *
 * Sources: [M68KPRM] chapter 8 (the operation code map and the instruction
 * formats), chapter 2 (the addressing modes, the brief and full extension
 * words), chapters 4 and 5 (the instruction pages, with the addressing mode
 * tables), and [MC68040UM] 9.6.1 for the instructions the 68040 does not
 * implement.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "tests/m68kdec.h"

/* The size of the buffer of one operand's text, which holds the longest memory operand or register list. */
#define M68KDEC_OPERAND_SIZE	96

/* The most operands of one instruction. */
#define M68KDEC_OPERAND_MAX	3

/* The size of the buffer of the mnemonic with its suffix. */
#define M68KDEC_NAME_SIZE	24

/* The addressing mode kinds, one bit each, so that an instruction names the set of kinds it takes. */
#define M68KDEC_EA_DN		0x0001U
#define M68KDEC_EA_AN		0x0002U
#define M68KDEC_EA_IND		0x0004U
#define M68KDEC_EA_POSTINC	0x0008U
#define M68KDEC_EA_PREDEC	0x0010U
#define M68KDEC_EA_D16		0x0020U
#define M68KDEC_EA_INDEX	0x0040U
#define M68KDEC_EA_ABSW		0x0080U
#define M68KDEC_EA_ABSL		0x0100U
#define M68KDEC_EA_IMM		0x0200U
#define M68KDEC_EA_PCD16	0x0400U
#define M68KDEC_EA_PCINDEX	0x0800U

/* Every addressing mode. */
#define M68KDEC_EA_ALL		0x0FFFU

/* The data addressing modes: every mode but an address register direct. */
#define M68KDEC_EA_DATA		(M68KDEC_EA_ALL & ~M68KDEC_EA_AN)

/* The alterable addressing modes: every mode that names a place that can be written. */
#define M68KDEC_EA_ALT		(M68KDEC_EA_ALL & ~(M68KDEC_EA_IMM | M68KDEC_EA_PCD16 | M68KDEC_EA_PCINDEX))

/* The data alterable addressing modes. */
#define M68KDEC_EA_DALT		(M68KDEC_EA_DATA & M68KDEC_EA_ALT)

/* The memory alterable addressing modes: the data alterable modes but a data register. */
#define M68KDEC_EA_MALT		(M68KDEC_EA_DALT & ~M68KDEC_EA_DN)

/* The control addressing modes: the modes that name a memory address without changing a register. */
#define M68KDEC_EA_CTRL		(M68KDEC_EA_IND | M68KDEC_EA_D16 | M68KDEC_EA_INDEX | M68KDEC_EA_ABSW | M68KDEC_EA_ABSL | M68KDEC_EA_PCD16 | M68KDEC_EA_PCINDEX)

/* The control alterable addressing modes. */
#define M68KDEC_EA_CTRL_ALT	(M68KDEC_EA_CTRL & M68KDEC_EA_ALT)

/*
 * What an immediate operand holds, which decides how many bytes follow and how it is written.
 */
enum m68kdec_immediate {
	M68KDEC_IMM_NONE,	/* the addressing mode does not take an immediate */
	M68KDEC_IMM_B,		/* a byte in the low byte of a word */
	M68KDEC_IMM_W,		/* a word */
	M68KDEC_IMM_L,		/* a long word */
	M68KDEC_IMM_FS,		/* a single precision value, written as its bits */
	M68KDEC_IMM_FD,		/* a double precision value, written as its bits */
	M68KDEC_IMM_FX		/* an extended precision value, written as its bits */
};

/*
 * How the fields of an instruction are read: which words follow, and in what order they are written.
 */
enum m68kdec_shape {
	M68KDEC_S_NONE,		/* no operand */
	M68KDEC_S_IMM_EA,	/* ori andi subi addi eori cmpi: size, immediate, ea */
	M68KDEC_S_BIT_DYN,	/* btst bchg bclr bset with the bit number in a data register */
	M68KDEC_S_BIT_STATIC,	/* the same with the bit number in an extension word */
	M68KDEC_S_CAS,		/* cas: size, a register word, a memory alterable ea */
	M68KDEC_S_MOVE,		/* move and movea */
	M68KDEC_S_EA_SIZED,	/* clr neg negx not tst: size, ea */
	M68KDEC_S_EXT,		/* ext.w ext.l extb.l */
	M68KDEC_S_SWAP,		/* swap */
	M68KDEC_S_LINK_W,	/* link with a word displacement */
	M68KDEC_S_LINK_L,	/* link with a long displacement */
	M68KDEC_S_UNLK,		/* unlk */
	M68KDEC_S_TRAP,		/* trap */
	M68KDEC_S_EA_CTRL,	/* jsr jmp pea: a control ea */
	M68KDEC_S_LEA,		/* lea */
	M68KDEC_S_MOVEM,	/* movem */
	M68KDEC_S_MUL_L,	/* mulu.l muls.l */
	M68KDEC_S_DIV_L,	/* divu.l divs.l divul.l divsl.l */
	M68KDEC_S_MULDIV_W,	/* mulu.w muls.w divu.w divs.w */
	M68KDEC_S_ADDQ,		/* addq subq */
	M68KDEC_S_SCC,		/* the conditional set */
	M68KDEC_S_DBCC,		/* the decrement and branch */
	M68KDEC_S_BCC,		/* bra bsr and the conditional branches */
	M68KDEC_S_MOVEQ,	/* moveq */
	M68KDEC_S_ALU,		/* add sub and or: ea to Dn or Dn to ea */
	M68KDEC_S_ALUA,		/* adda suba cmpa */
	M68KDEC_S_ALUX,		/* addx subx */
	M68KDEC_S_CMP,		/* cmp */
	M68KDEC_S_EOR,		/* eor */
	M68KDEC_S_SHIFT_MEM,	/* the memory shifts and rotates */
	M68KDEC_S_SHIFT_REG,	/* the register shifts and rotates */
	M68KDEC_S_FPU		/* the floating-point coprocessor instructions */
};

/* The source of an add, sub or cmp may be an address register (word and long), where that of and and or may not. */
#define M68KDEC_F_SOURCE_AN	0x01U

/*
 * One row of the operation code map: the bits the first word fixes, and how the instruction is read.
 */
struct m68kdec_row {
	unsigned short value;		/* the bits of the first word that the mask selects */
	unsigned short mask;		/* which bits of the first word the row fixes */
	unsigned char shape;		/* enum m68kdec_shape */
	unsigned char flags;		/* M68KDEC_F_* */
	const char *name;		/* the mnemonic, or its stem */
};

/*
 * The text being built from one instruction: the bytes consumed, the mnemonic and the operands.
 */
struct m68kdec_state {
	const unsigned char *bytes;	/* the caller's bytes */
	size_t length;			/* how many of them there are */
	size_t position;		/* how many have been consumed */
	int failed;			/* set when a text did not fit or the bytes ended */
	char name[M68KDEC_NAME_SIZE];	/* the mnemonic with its suffix */
	char operand[M68KDEC_OPERAND_MAX][M68KDEC_OPERAND_SIZE];	/* the operands in the order they are written */
	unsigned operand_count;		/* how many operands are filled */
};

/*
 * One floating-point arithmetic operation: its opmode, how it is written, and its name.
 */
struct m68kdec_fp_op {
	unsigned char opmode;		/* the 7-bit opmode of the command word */
	unsigned char form;		/* 0 for source and destination, 1 for a test (source only), 2 for sincos */
	const char *name;
};

/*
 * The names of the shifts and rotates: the row is the type, the column is the direction (0 right, 1 left).
 */
static const char *const m68kdec_shift_name[4][2] = {
	{ "asr", "asl" },
	{ "lsr", "lsl" },
	{ "roxr", "roxl" },
	{ "ror", "rol" }
};

/*
 * The names of the bit operations by the 2-bit type field.
 */
static const char *const m68kdec_bit_name[4] = { "btst", "bchg", "bclr", "bset" };

/*
 * The names of the 16 integer conditions by the 4-bit condition field.
 *
 * Values referenced: [M68KPRM] 3.6 Table 3-19 (the conditional tests and their encodings).
 */
static const char *const m68kdec_condition_name[16] = {
	"t", "f", "hi", "ls", "cc", "cs", "ne", "eq",
	"vc", "vs", "pl", "mi", "ge", "lt", "gt", "le"
};

/*
 * The names of the 32 floating-point conditions by the 5-bit predicate.
 *
 * Values referenced: [M68KPRM] 8 Table 8-1 (the conditional predicate field encoding).
 */
static const char *const m68kdec_fp_condition_name[32] = {
	"f", "eq", "ogt", "oge", "olt", "ole", "ogl", "or",
	"un", "ueq", "ugt", "uge", "ult", "ule", "ne", "t",
	"sf", "seq", "gt", "ge", "lt", "le", "gl", "gle",
	"ngle", "ngl", "nle", "nlt", "nge", "ngt", "sne", "st"
};

/*
 * The letters of the floating-point data formats by the 3-bit format field; a space marks the packed decimal formats.
 *
 * Values referenced: [M68KPRM] 8.1.4 (the source specifier field: L, S, X, P, W, D, B).
 */
static const char m68kdec_fp_format_letter[8] = { 'l', 's', 'x', ' ', 'w', 'd', 'b', ' ' };

/*
 * The floating-point arithmetic operations by opmode.
 *
 * Values referenced: [M68KPRM] 8 (the instruction formats of the floating-point instructions give the opmode of each) and the Opmode field of each instruction page in 5 (the single and double precision forms of the 68040).
 */
static const struct m68kdec_fp_op m68kdec_fp_ops[] = {
	{ 0x00, 0, "fmove" },
	{ 0x01, 0, "fint" },
	{ 0x02, 0, "fsinh" },
	{ 0x03, 0, "fintrz" },
	{ 0x04, 0, "fsqrt" },
	{ 0x06, 0, "flognp1" },
	{ 0x08, 0, "fetoxm1" },
	{ 0x09, 0, "ftanh" },
	{ 0x0A, 0, "fatan" },
	{ 0x0C, 0, "fasin" },
	{ 0x0D, 0, "fatanh" },
	{ 0x0E, 0, "fsin" },
	{ 0x0F, 0, "ftan" },
	{ 0x10, 0, "fetox" },
	{ 0x11, 0, "ftwotox" },
	{ 0x12, 0, "ftentox" },
	{ 0x14, 0, "flogn" },
	{ 0x15, 0, "flog10" },
	{ 0x16, 0, "flog2" },
	{ 0x18, 0, "fabs" },
	{ 0x19, 0, "fcosh" },
	{ 0x1A, 0, "fneg" },
	{ 0x1C, 0, "facos" },
	{ 0x1D, 0, "fcos" },
	{ 0x1E, 0, "fgetexp" },
	{ 0x1F, 0, "fgetman" },
	{ 0x20, 0, "fdiv" },
	{ 0x21, 0, "fmod" },
	{ 0x22, 0, "fadd" },
	{ 0x23, 0, "fmul" },
	{ 0x24, 0, "fsgldiv" },
	{ 0x25, 0, "frem" },
	{ 0x26, 0, "fscale" },
	{ 0x27, 0, "fsglmul" },
	{ 0x28, 0, "fsub" },
	{ 0x30, 2, "fsincos" },
	{ 0x31, 2, "fsincos" },
	{ 0x32, 2, "fsincos" },
	{ 0x33, 2, "fsincos" },
	{ 0x34, 2, "fsincos" },
	{ 0x35, 2, "fsincos" },
	{ 0x36, 2, "fsincos" },
	{ 0x37, 2, "fsincos" },
	{ 0x38, 0, "fcmp" },
	{ 0x3A, 1, "ftst" },
	{ 0x40, 0, "fsmove" },
	{ 0x41, 0, "fssqrt" },
	{ 0x44, 0, "fdmove" },
	{ 0x45, 0, "fdsqrt" },
	{ 0x58, 0, "fsabs" },
	{ 0x5A, 0, "fsneg" },
	{ 0x5C, 0, "fdabs" },
	{ 0x5E, 0, "fdneg" },
	{ 0x60, 0, "fsdiv" },
	{ 0x62, 0, "fsadd" },
	{ 0x63, 0, "fsmul" },
	{ 0x64, 0, "fddiv" },
	{ 0x66, 0, "fdadd" },
	{ 0x67, 0, "fdmul" },
	{ 0x68, 0, "fssub" },
	{ 0x6C, 0, "fdsub" }
};

/*
 * The instructions of the operation code map.  The first row that matches the first word is used, so a row that
 * singles out a few encodings of a wider group comes before the group.
 *
 * Values referenced: [M68KPRM] 8.2 Table 8-2 (bits 15-12 of the operation code) and 8 (the instruction format of each instruction: the fixed bits of the first word, the size field, the opmode field and the mode and register fields).
 */
static const struct m68kdec_row m68kdec_rows[] = {
	/* Group 0000: the immediate operations and the bit operations; cas takes the size code 11 that those leave unused. */
	{ 0x0AC0, 0xFFC0, M68KDEC_S_CAS, 0, "cas" },
	{ 0x0CC0, 0xFFC0, M68KDEC_S_CAS, 0, "cas" },
	{ 0x0EC0, 0xFFC0, M68KDEC_S_CAS, 0, "cas" },
	{ 0x0000, 0xFF00, M68KDEC_S_IMM_EA, 0, "ori" },
	{ 0x0200, 0xFF00, M68KDEC_S_IMM_EA, 0, "andi" },
	{ 0x0400, 0xFF00, M68KDEC_S_IMM_EA, 0, "subi" },
	{ 0x0600, 0xFF00, M68KDEC_S_IMM_EA, 0, "addi" },
	{ 0x0800, 0xFF00, M68KDEC_S_BIT_STATIC, 0, "" },
	{ 0x0A00, 0xFF00, M68KDEC_S_IMM_EA, 0, "eori" },
	{ 0x0C00, 0xFF00, M68KDEC_S_IMM_EA, 0, "cmpi" },
	{ 0x0100, 0xF100, M68KDEC_S_BIT_DYN, 0, "" },

	/* Groups 0001, 0010 and 0011: move byte, long and word. */
	{ 0x1000, 0xF000, M68KDEC_S_MOVE, 0, "move" },
	{ 0x2000, 0xF000, M68KDEC_S_MOVE, 0, "move" },
	{ 0x3000, 0xF000, M68KDEC_S_MOVE, 0, "move" },

	/* Group 0100: the miscellaneous instructions. */
	{ 0x4AFC, 0xFFFF, M68KDEC_S_NONE, 0, "illegal" },
	{ 0x4E71, 0xFFFF, M68KDEC_S_NONE, 0, "nop" },
	{ 0x4E75, 0xFFFF, M68KDEC_S_NONE, 0, "rts" },
	{ 0x4E40, 0xFFF0, M68KDEC_S_TRAP, 0, "trap" },
	{ 0x4E50, 0xFFF8, M68KDEC_S_LINK_W, 0, "link.w" },
	{ 0x4E58, 0xFFF8, M68KDEC_S_UNLK, 0, "unlk" },
	{ 0x4E80, 0xFFC0, M68KDEC_S_EA_CTRL, 0, "jsr" },
	{ 0x4EC0, 0xFFC0, M68KDEC_S_EA_CTRL, 0, "jmp" },
	{ 0x4808, 0xFFF8, M68KDEC_S_LINK_L, 0, "link.l" },
	{ 0x4840, 0xFFF8, M68KDEC_S_SWAP, 0, "swap" },
	{ 0x4880, 0xFFF8, M68KDEC_S_EXT, 0, "ext.w" },
	{ 0x48C0, 0xFFF8, M68KDEC_S_EXT, 0, "ext.l" },
	{ 0x49C0, 0xFFF8, M68KDEC_S_EXT, 0, "extb.l" },
	{ 0x4840, 0xFFC0, M68KDEC_S_EA_CTRL, 0, "pea" },
	{ 0x4880, 0xFB80, M68KDEC_S_MOVEM, 0, "movem" },
	{ 0x4C00, 0xFFC0, M68KDEC_S_MUL_L, 0, "" },
	{ 0x4C40, 0xFFC0, M68KDEC_S_DIV_L, 0, "" },
	{ 0x41C0, 0xF1C0, M68KDEC_S_LEA, 0, "lea" },
	{ 0x4000, 0xFF00, M68KDEC_S_EA_SIZED, 0, "negx" },
	{ 0x4200, 0xFF00, M68KDEC_S_EA_SIZED, 0, "clr" },
	{ 0x4400, 0xFF00, M68KDEC_S_EA_SIZED, 0, "neg" },
	{ 0x4600, 0xFF00, M68KDEC_S_EA_SIZED, 0, "not" },
	{ 0x4A00, 0xFF00, M68KDEC_S_EA_SIZED, 0, "tst" },

	/* Group 0101: addq, subq, the conditional set and the decrement and branch. */
	{ 0x50C8, 0xF0F8, M68KDEC_S_DBCC, 0, "db" },
	{ 0x50C0, 0xF0C0, M68KDEC_S_SCC, 0, "s" },
	{ 0x5000, 0xF100, M68KDEC_S_ADDQ, 0, "addq" },
	{ 0x5100, 0xF100, M68KDEC_S_ADDQ, 0, "subq" },

	/* Group 0110: the branches. */
	{ 0x6000, 0xF000, M68KDEC_S_BCC, 0, "b" },

	/* Group 0111: moveq. */
	{ 0x7000, 0xF100, M68KDEC_S_MOVEQ, 0, "moveq" },

	/* Group 1000: or and the word divisions. */
	{ 0x80C0, 0xF1C0, M68KDEC_S_MULDIV_W, 0, "divu" },
	{ 0x81C0, 0xF1C0, M68KDEC_S_MULDIV_W, 0, "divs" },
	{ 0x8000, 0xF000, M68KDEC_S_ALU, 0, "or" },

	/* Group 1001: sub, suba and subx. */
	{ 0x90C0, 0xF0C0, M68KDEC_S_ALUA, 0, "suba" },
	{ 0x9100, 0xF130, M68KDEC_S_ALUX, 0, "subx" },
	{ 0x9000, 0xF000, M68KDEC_S_ALU, M68KDEC_F_SOURCE_AN, "sub" },

	/* Group 1011: cmp, cmpa and eor. */
	{ 0xB0C0, 0xF0C0, M68KDEC_S_ALUA, 0, "cmpa" },
	{ 0xB100, 0xF100, M68KDEC_S_EOR, 0, "eor" },
	{ 0xB000, 0xF100, M68KDEC_S_CMP, 0, "cmp" },

	/* Group 1100: and and the word multiplications. */
	{ 0xC0C0, 0xF1C0, M68KDEC_S_MULDIV_W, 0, "mulu" },
	{ 0xC1C0, 0xF1C0, M68KDEC_S_MULDIV_W, 0, "muls" },
	{ 0xC000, 0xF000, M68KDEC_S_ALU, 0, "and" },

	/* Group 1101: add, adda and addx. */
	{ 0xD0C0, 0xF0C0, M68KDEC_S_ALUA, 0, "adda" },
	{ 0xD100, 0xF130, M68KDEC_S_ALUX, 0, "addx" },
	{ 0xD000, 0xF000, M68KDEC_S_ALU, M68KDEC_F_SOURCE_AN, "add" },

	/* Group 1110: the shifts and rotates (the bit field instructions reach the register row with a size of 3 and are refused). */
	{ 0xE0C0, 0xF8C0, M68KDEC_S_SHIFT_MEM, 0, "" },
	{ 0xE000, 0xF000, M68KDEC_S_SHIFT_REG, 0, "" },

	/* Group 1111: the coprocessor instructions. */
	{ 0xF000, 0xF000, M68KDEC_S_FPU, 0, "" }
};

/* Forward declarations of the static functions. */
static int m68kdec_fetch16(struct m68kdec_state *state, unsigned *value);
static int m68kdec_fetch32(struct m68kdec_state *state, uint32_t *value);
static int m68kdec_fetch_bytes(struct m68kdec_state *state, unsigned count, unsigned char *data);
static void m68kdec_cat(struct m68kdec_state *state, char *buffer, size_t size, const char *text);
static void m68kdec_cat_signed(struct m68kdec_state *state, char *buffer, size_t size, int64_t value);
static void m68kdec_cat_data(struct m68kdec_state *state, char *buffer, size_t size, unsigned number);
static void m68kdec_cat_addr(struct m68kdec_state *state, char *buffer, size_t size, unsigned number);
static void m68kdec_cat_fp(struct m68kdec_state *state, char *buffer, size_t size, unsigned number);
static void m68kdec_cat_target(struct m68kdec_state *state, char *buffer, size_t size, int64_t displacement);
static void m68kdec_cat_hex_bytes(struct m68kdec_state *state, char *buffer, size_t size, const unsigned char *data, unsigned count);
static char *m68kdec_slot(struct m68kdec_state *state, unsigned index);
static void m68kdec_set_name(struct m68kdec_state *state, const char *stem, const char *suffix);
static int m68kdec_ea_kind(unsigned mode, unsigned reg, unsigned *kind);
static int m68kdec_index_operand(struct m68kdec_state *state, const char *base, char *out);
static int m68kdec_ea(struct m68kdec_state *state, unsigned mode, unsigned reg, unsigned allowed, unsigned immediate, char *out);
static int m68kdec_signed_displacement(struct m68kdec_state *state, unsigned size, int32_t *value);
static void m68kdec_cat_register_list(struct m68kdec_state *state, char *buffer, size_t size, unsigned mask, unsigned count, int floating);
static int m68kdec_size_suffix(unsigned size_code, const char **suffix);
static unsigned m68kdec_immediate_for_size(unsigned size_code);
static int m68kdec_shape_imm_ea(struct m68kdec_state *state, const struct m68kdec_row *row, unsigned word);
static int m68kdec_shape_bit(struct m68kdec_state *state, unsigned word, int dynamic);
static int m68kdec_shape_cas(struct m68kdec_state *state, const struct m68kdec_row *row, unsigned word);
static int m68kdec_shape_move(struct m68kdec_state *state, unsigned word);
static int m68kdec_shape_ea_sized(struct m68kdec_state *state, const struct m68kdec_row *row, unsigned word);
static int m68kdec_shape_misc(struct m68kdec_state *state, const struct m68kdec_row *row, unsigned word);
static int m68kdec_shape_movem(struct m68kdec_state *state, unsigned word);
static int m68kdec_shape_muldiv_l(struct m68kdec_state *state, unsigned word, int divide);
static int m68kdec_shape_muldiv_w(struct m68kdec_state *state, const struct m68kdec_row *row, unsigned word);
static int m68kdec_shape_quick_and_branch(struct m68kdec_state *state, const struct m68kdec_row *row, unsigned word);
static int m68kdec_shape_alu(struct m68kdec_state *state, const struct m68kdec_row *row, unsigned word);
static int m68kdec_shape_shift(struct m68kdec_state *state, unsigned word, int memory);
static int m68kdec_fpu(struct m68kdec_state *state, unsigned word);
static int m68kdec_fpu_arithmetic(struct m68kdec_state *state, unsigned word, unsigned command);
static int m68kdec_fpu_move_out(struct m68kdec_state *state, unsigned word, unsigned command);
static int m68kdec_fpu_control(struct m68kdec_state *state, unsigned word, unsigned command);
static int m68kdec_fpu_movem(struct m68kdec_state *state, unsigned word, unsigned command);
static int m68kdec_fpu_scc(struct m68kdec_state *state, unsigned word);
static int m68kdec_fpu_branch(struct m68kdec_state *state, unsigned word);
static int m68kdec_compose(const struct m68kdec_state *state, char *text, size_t text_size);

/*
 * Decodes the instruction at bytes into its canonical text.
 *
 * Returns 0 with the text and the instruction's length in bytes, or -1 for
 * an encoding outside the subset, a byte string that ends inside the
 * instruction, or a text that does not fit text_size.
 */
int
m68kdec_decode(
	const unsigned char *bytes,
	size_t length,
	char *text,
	size_t text_size,
	unsigned *inst_length)
{
	struct m68kdec_state state;
	const struct m68kdec_row *row;
	unsigned word;
	size_t index;
	size_t row_count;
	int status;

	/* Starts with an empty answer so that a refusal leaves no text behind. */
	if (text_size > 0)
		text[0] = '\0';
	memset(&state, 0, sizeof(state));
	state.bytes = bytes;
	state.length = length;

	/* Reads the first word of the instruction. */
	status = m68kdec_fetch16(&state, &word);
	if (status != 0)
		return -1;

	/* Finds the first row of the operation code map whose fixed bits match the word. */
	row = NULL;
	row_count = sizeof(m68kdec_rows) / sizeof(m68kdec_rows[0]);
	for (index = 0;
	     index < row_count;
	     index++) {
		if ((word & m68kdec_rows[index].mask) == m68kdec_rows[index].value) {
			row = &m68kdec_rows[index];
			break;
		}
	}

	/* Refuses a word that no row of the map describes. */
	if (row == NULL)
		return -1;

	/* Reads the fields the row names into the mnemonic and the operands. */
	switch (row->shape) {
	case M68KDEC_S_NONE:
		m68kdec_set_name(&state, row->name, NULL);
		status = 0;
		break;
	case M68KDEC_S_IMM_EA:
		status = m68kdec_shape_imm_ea(&state, row, word);
		break;
	case M68KDEC_S_BIT_DYN:
		status = m68kdec_shape_bit(&state, word, 1);
		break;
	case M68KDEC_S_BIT_STATIC:
		status = m68kdec_shape_bit(&state, word, 0);
		break;
	case M68KDEC_S_CAS:
		status = m68kdec_shape_cas(&state, row, word);
		break;
	case M68KDEC_S_MOVE:
		status = m68kdec_shape_move(&state, word);
		break;
	case M68KDEC_S_EA_SIZED:
		status = m68kdec_shape_ea_sized(&state, row, word);
		break;
	case M68KDEC_S_EXT:
	case M68KDEC_S_SWAP:
	case M68KDEC_S_LINK_W:
	case M68KDEC_S_LINK_L:
	case M68KDEC_S_UNLK:
	case M68KDEC_S_TRAP:
	case M68KDEC_S_EA_CTRL:
	case M68KDEC_S_LEA:
		status = m68kdec_shape_misc(&state, row, word);
		break;
	case M68KDEC_S_MOVEM:
		status = m68kdec_shape_movem(&state, word);
		break;
	case M68KDEC_S_MUL_L:
		status = m68kdec_shape_muldiv_l(&state, word, 0);
		break;
	case M68KDEC_S_DIV_L:
		status = m68kdec_shape_muldiv_l(&state, word, 1);
		break;
	case M68KDEC_S_MULDIV_W:
		status = m68kdec_shape_muldiv_w(&state, row, word);
		break;
	case M68KDEC_S_ADDQ:
	case M68KDEC_S_SCC:
	case M68KDEC_S_DBCC:
	case M68KDEC_S_BCC:
	case M68KDEC_S_MOVEQ:
		status = m68kdec_shape_quick_and_branch(&state, row, word);
		break;
	case M68KDEC_S_ALU:
	case M68KDEC_S_ALUA:
	case M68KDEC_S_ALUX:
	case M68KDEC_S_CMP:
	case M68KDEC_S_EOR:
		status = m68kdec_shape_alu(&state, row, word);
		break;
	case M68KDEC_S_SHIFT_MEM:
		status = m68kdec_shape_shift(&state, word, 1);
		break;
	case M68KDEC_S_SHIFT_REG:
		status = m68kdec_shape_shift(&state, word, 0);
		break;
	case M68KDEC_S_FPU:
		status = m68kdec_fpu(&state, word);
		break;
	default:
		status = -1;
		break;
	}

	/* Refuses an instruction whose fields the format does not allow. */
	if (status != 0)
		return -1;

	/* Refuses an instruction whose bytes ran out or whose text overflowed a buffer. */
	if (state.failed)
		return -1;

	/* Writes the mnemonic and the operands into the caller's text. */
	status = m68kdec_compose(&state, text, text_size);
	if (status != 0) {
		if (text_size > 0)
			text[0] = '\0';
		return -1;
	}

	/* Succeeded: reports how many bytes the instruction takes. */
	*inst_length = (unsigned)state.position;
	return 0;
}

/*
 * Reads the next big-endian word of the instruction.
 */
static int
m68kdec_fetch16(
	struct m68kdec_state *state,
	unsigned *value)
{
	/* Refuses a read past the end of the bytes. */
	if (state->position + 2 > state->length) {
		state->failed = 1;
		return -1;
	}

	/* Assembles the two bytes, the more significant first. */
	*value = ((unsigned)state->bytes[state->position] << 8) | (unsigned)state->bytes[state->position + 1];
	state->position += 2;

	/* Succeeded: the word is read. */
	return 0;
}

/*
 * Reads the next long word of the instruction: two words, the more significant first.
 */
static int
m68kdec_fetch32(
	struct m68kdec_state *state,
	uint32_t *value)
{
	unsigned high;
	unsigned low;
	int status;

	/* Reads the more significant word. */
	status = m68kdec_fetch16(state, &high);
	if (status != 0)
		return -1;

	/* Reads the less significant word. */
	status = m68kdec_fetch16(state, &low);
	if (status != 0)
		return -1;

	/* Joins the words. */
	*value = ((uint32_t)high << 16) | (uint32_t)low;

	/* Succeeded: the long word is read. */
	return 0;
}

/*
 * Copies the next count bytes (an even number) of the instruction without interpreting them.
 */
static int
m68kdec_fetch_bytes(
	struct m68kdec_state *state,
	unsigned count,
	unsigned char *data)
{
	/* Refuses a read past the end of the bytes. */
	if (state->position + count > state->length) {
		state->failed = 1;
		return -1;
	}

	/* Copies the bytes as they are. */
	memcpy(data, state->bytes + state->position, count);
	state->position += count;

	/* Succeeded: the bytes are read. */
	return 0;
}

/*
 * Appends text to a buffer of the given size, marking the decode failed when it does not fit.
 */
static void
m68kdec_cat(
	struct m68kdec_state *state,
	char *buffer,
	size_t size,
	const char *text)
{
	size_t used;
	size_t add;

	/* Measures what is there and what is added. */
	used = strlen(buffer);
	add = strlen(text);

	/* Refuses text that does not fit with its end. */
	if (used + add + 1 > size) {
		state->failed = 1;
		return;
	}

	/* Appends the text with its end. */
	memcpy(buffer + used, text, add + 1);
}

/*
 * Appends a signed decimal number.
 */
static void
m68kdec_cat_signed(
	struct m68kdec_state *state,
	char *buffer,
	size_t size,
	int64_t value)
{
	char digits[24];
	char text[26];
	uint64_t magnitude;
	unsigned count;
	unsigned index;
	size_t length;

	/* Takes the magnitude so that the most negative value needs no special case. */
	if (value < 0) {
		magnitude = (uint64_t)0 - (uint64_t)value;
	} else {
		magnitude = (uint64_t)value;
	}

	/* Collects the digits, the least significant first. */
	count = 0;
	do {
		digits[count] = (char)('0' + (int)(magnitude % 10));
		count++;
		magnitude /= 10;
	} while (magnitude != 0);

	/* Writes the sign and the digits, the most significant first. */
	length = 0;
	if (value < 0) {
		text[length] = '-';
		length++;
	}
	for (index = count;
	     index > 0;
	     index--) {
		text[length] = digits[index - 1];
		length++;
	}
	text[length] = '\0';

	/* Appends the number. */
	m68kdec_cat(state, buffer, size, text);
}

/*
 * Appends the name of a data register, %d0 to %d7.
 */
static void
m68kdec_cat_data(
	struct m68kdec_state *state,
	char *buffer,
	size_t size,
	unsigned number)
{
	char text[4];

	/* Builds the name. */
	text[0] = '%';
	text[1] = 'd';
	text[2] = (char)('0' + (int)(number & 7));
	text[3] = '\0';

	/* Appends the name. */
	m68kdec_cat(state, buffer, size, text);
}

/*
 * Appends the name of an address register, %a0 to %a6, and %sp for a7.
 */
static void
m68kdec_cat_addr(
	struct m68kdec_state *state,
	char *buffer,
	size_t size,
	unsigned number)
{
	char text[4];

	/* Names the stack pointer by its own name. */
	if ((number & 7) == 7) {
		m68kdec_cat(state, buffer, size, "%sp");
		return;
	}

	/* Builds the name of the other registers. */
	text[0] = '%';
	text[1] = 'a';
	text[2] = (char)('0' + (int)(number & 7));
	text[3] = '\0';

	/* Appends the name. */
	m68kdec_cat(state, buffer, size, text);
}

/*
 * Appends the name of a floating-point data register, %fp0 to %fp7.
 */
static void
m68kdec_cat_fp(
	struct m68kdec_state *state,
	char *buffer,
	size_t size,
	unsigned number)
{
	char text[5];

	/* Builds the name. */
	text[0] = '%';
	text[1] = 'f';
	text[2] = 'p';
	text[3] = (char)('0' + (int)(number & 7));
	text[4] = '\0';

	/* Appends the name. */
	m68kdec_cat(state, buffer, size, text);
}

/*
 * Appends a branch target: .+N or .-N where N is the distance from the start of the instruction.
 *
 * The displacement of every branch counts from the address of the word after
 * the first word of the instruction, so the distance is two more.
 */
static void
m68kdec_cat_target(
	struct m68kdec_state *state,
	char *buffer,
	size_t size,
	int64_t displacement)
{
	int64_t distance;

	/* Counts the distance from the start of the instruction. */
	distance = displacement + 2;

	/* Writes the sign, then the magnitude. */
	if (distance < 0) {
		m68kdec_cat(state, buffer, size, ".-");
		m68kdec_cat_signed(state, buffer, size, -distance);
	} else {
		m68kdec_cat(state, buffer, size, ".+");
		m68kdec_cat_signed(state, buffer, size, distance);
	}
}

/*
 * Appends bytes as "0x" and lowercase hexadecimal digits, the first byte first.
 */
static void
m68kdec_cat_hex_bytes(
	struct m68kdec_state *state,
	char *buffer,
	size_t size,
	const unsigned char *data,
	unsigned count)
{
	static const char digits[] = "0123456789abcdef";
	char text[3];
	unsigned index;

	/* Writes the prefix. */
	m68kdec_cat(state, buffer, size, "0x");

	/* Writes each byte as two digits. */
	for (index = 0;
	     index < count;
	     index++) {
		text[0] = digits[(data[index] >> 4) & 15];
		text[1] = digits[data[index] & 15];
		text[2] = '\0';
		m68kdec_cat(state, buffer, size, text);
	}
}

/*
 * Returns the empty buffer of operand number index, counting it as filled.
 */
static char *
m68kdec_slot(
	struct m68kdec_state *state,
	unsigned index)
{
	/* Counts the operand and clears its text. */
	if (index + 1 > state->operand_count)
		state->operand_count = index + 1;
	state->operand[index][0] = '\0';

	/* Succeeded: the buffer is ready to be written. */
	return state->operand[index];
}

/*
 * Sets the mnemonic: a stem and an optional suffix such as ".l".
 */
static void
m68kdec_set_name(
	struct m68kdec_state *state,
	const char *stem,
	const char *suffix)
{
	/* Writes the stem, then the suffix. */
	state->name[0] = '\0';
	m68kdec_cat(state, state->name, sizeof(state->name), stem);
	if (suffix != NULL)
		m68kdec_cat(state, state->name, sizeof(state->name), suffix);
}

/*
 * Names the suffix of the operation size in the 2-bit size field: ".b", ".w" or ".l"; -1 for the value 3.
 */
static int
m68kdec_size_suffix(
	unsigned size_code,
	const char **suffix)
{
	/* Names the three sizes. */
	if (size_code == 0) {
		*suffix = ".b";
	} else if (size_code == 1) {
		*suffix = ".w";
	} else if (size_code == 2) {
		*suffix = ".l";
	} else {
		return -1;
	}

	/* Succeeded: the suffix is named. */
	return 0;
}

/*
 * Names the immediate that goes with the operation size of the 2-bit size field.
 */
static unsigned
m68kdec_immediate_for_size(
	unsigned size_code)
{
	/* Maps byte, word and long. */
	if (size_code == 0)
		return M68KDEC_IMM_B;
	if (size_code == 1)
		return M68KDEC_IMM_W;

	/* Succeeded: the long word is the last size. */
	return M68KDEC_IMM_L;
}

/*
 * Classifies a mode and register field into the kind of addressing mode (one bit); -1 for a combination that names none.
 *
 * Values referenced: [M68KPRM] 2.2 Table 2-1 and the Effective Address Encoding Summary of 2.3 (mode 7 with register 0 to 4 selects the absolute modes, the program counter modes and the immediate).
 */
static int
m68kdec_ea_kind(
	unsigned mode,
	unsigned reg,
	unsigned *kind)
{
	/* Names the modes whose mode field alone decides. */
	switch (mode) {
	case 0:
		*kind = M68KDEC_EA_DN;
		return 0;
	case 1:
		*kind = M68KDEC_EA_AN;
		return 0;
	case 2:
		*kind = M68KDEC_EA_IND;
		return 0;
	case 3:
		*kind = M68KDEC_EA_POSTINC;
		return 0;
	case 4:
		*kind = M68KDEC_EA_PREDEC;
		return 0;
	case 5:
		*kind = M68KDEC_EA_D16;
		return 0;
	case 6:
		*kind = M68KDEC_EA_INDEX;
		return 0;
	default:
		break;
	}

	/* Names the modes of mode 7, which the register field selects. */
	switch (reg) {
	case 0:
		*kind = M68KDEC_EA_ABSW;
		return 0;
	case 1:
		*kind = M68KDEC_EA_ABSL;
		return 0;
	case 2:
		*kind = M68KDEC_EA_PCD16;
		return 0;
	case 3:
		*kind = M68KDEC_EA_PCINDEX;
		return 0;
	case 4:
		*kind = M68KDEC_EA_IMM;
		return 0;
	default:
		break;
	}

	/* Refuses the unassigned combinations of mode 7. */
	return -1;
}

/*
 * Reads the extension word of an indexed mode (and its base displacement) and writes the operand.
 *
 * The brief form is an 8-bit displacement, an index register with its size and scale.  The full form has
 * a base displacement of none, one or two words and may drop the index; the forms that suppress the base
 * register or go through memory are refused.
 *
 * Values referenced: [M68KPRM] 2.1 Figure 2-2 and Table 2-1 (the fields of the brief and full extension words), Table 2-2 (the index and indirect selection), 2.5 (the full extension addressing modes).
 */
static int
m68kdec_index_operand(
	struct m68kdec_state *state,
	const char *base,
	char *out)
{
	unsigned extension;
	unsigned scale;
	unsigned size_code;
	int32_t displacement;
	uint32_t long_value;
	unsigned word_value;
	int index_suppressed;
	int status;

	/* Reads the extension word. */
	status = m68kdec_fetch16(state, &extension);
	if (status != 0)
		return -1;

	/* Takes the displacement of the brief form from the low byte, or reads the base displacement of the full form. */
	index_suppressed = 0;
	displacement = 0;
	if ((extension & 0x0100U) == 0) {
		displacement = (int32_t)(extension & 0xFFU);
		if (displacement >= 128)
			displacement -= 256;
	} else {
		/* Refuses a suppressed base register, a memory indirect form and the reserved bits. */
		if ((extension & 0x0080U) != 0)
			return -1;
		if ((extension & 0x0008U) != 0)
			return -1;
		if ((extension & 0x0007U) != 0)
			return -1;

		/* Takes the index suppress bit, and requires the index fields to be zero when there is no index. */
		if ((extension & 0x0040U) != 0) {
			index_suppressed = 1;
			if ((extension & 0xFE00U) != 0)
				return -1;
		}

		/* Reads the base displacement by its size: none, a word or a long word. */
		size_code = (extension >> 4) & 3U;
		if (size_code == 0) {
			return -1;
		} else if (size_code == 2) {
			status = m68kdec_fetch16(state, &word_value);
			if (status != 0)
				return -1;
			displacement = (int32_t)word_value;
			if (displacement >= 32768)
				displacement -= 65536;
		} else if (size_code == 3) {
			status = m68kdec_fetch32(state, &long_value);
			if (status != 0)
				return -1;
			displacement = (int32_t)long_value;
		}
	}

	/* Writes the displacement and the base register. */
	m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, "(");
	m68kdec_cat_signed(state, out, M68KDEC_OPERAND_SIZE, displacement);
	m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, ",");
	m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, base);

	/* Writes the index register with its size and scale unless the index is suppressed. */
	if (!index_suppressed) {
		m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, ",");
		if ((extension & 0x8000U) != 0) {
			m68kdec_cat_addr(state, out, M68KDEC_OPERAND_SIZE, (extension >> 12) & 7U);
		} else {
			m68kdec_cat_data(state, out, M68KDEC_OPERAND_SIZE, (extension >> 12) & 7U);
		}
		if ((extension & 0x0800U) != 0) {
			m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, ".l*");
		} else {
			m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, ".w*");
		}
		scale = 1U << ((extension >> 9) & 3U);
		m68kdec_cat_signed(state, out, M68KDEC_OPERAND_SIZE, (int64_t)scale);
	}
	m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, ")");

	/* Succeeded: the operand is written. */
	return 0;
}

/*
 * Reads a displacement of the given size code (1 for a word, 2 for a long word), sign-extended.
 */
static int
m68kdec_signed_displacement(
	struct m68kdec_state *state,
	unsigned size,
	int32_t *value)
{
	unsigned word_value;
	uint32_t long_value;
	int status;

	/* Reads a word and extends its sign. */
	if (size == 1) {
		status = m68kdec_fetch16(state, &word_value);
		if (status != 0)
			return -1;
		*value = (int32_t)word_value;
		if (*value >= 32768)
			*value -= 65536;
		return 0;
	}

	/* Reads a long word. */
	status = m68kdec_fetch32(state, &long_value);
	if (status != 0)
		return -1;
	*value = (int32_t)long_value;

	/* Succeeded: the displacement is read. */
	return 0;
}

/*
 * Decodes one effective address into out, reading its extension words, when its kind is one of those allowed.
 *
 * Returns -1 for a kind the instruction does not take, for a kind that needs an immediate when immediate is
 * M68KDEC_IMM_NONE, or for a reserved field.
 */
static int
m68kdec_ea(
	struct m68kdec_state *state,
	unsigned mode,
	unsigned reg,
	unsigned allowed,
	unsigned immediate,
	char *out)
{
	unsigned kind;
	unsigned word_value;
	uint32_t long_value;
	unsigned char data[12];
	char base[8];
	unsigned data_count;
	int32_t displacement;
	int status;

	/* Refuses a mode and register combination that names no addressing mode. */
	status = m68kdec_ea_kind(mode, reg, &kind);
	if (status != 0)
		return -1;

	/* Refuses an addressing mode the instruction does not take. */
	if ((allowed & kind) == 0)
		return -1;

	/* Reads and writes the operand by its kind. */
	switch (kind) {
	case M68KDEC_EA_DN:
		m68kdec_cat_data(state, out, M68KDEC_OPERAND_SIZE, reg);
		break;
	case M68KDEC_EA_AN:
		m68kdec_cat_addr(state, out, M68KDEC_OPERAND_SIZE, reg);
		break;
	case M68KDEC_EA_IND:
		m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, "(");
		m68kdec_cat_addr(state, out, M68KDEC_OPERAND_SIZE, reg);
		m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, ")");
		break;
	case M68KDEC_EA_POSTINC:
		m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, "(");
		m68kdec_cat_addr(state, out, M68KDEC_OPERAND_SIZE, reg);
		m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, ")+");
		break;
	case M68KDEC_EA_PREDEC:
		m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, "-(");
		m68kdec_cat_addr(state, out, M68KDEC_OPERAND_SIZE, reg);
		m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, ")");
		break;
	case M68KDEC_EA_D16:
		status = m68kdec_signed_displacement(state, 1, &displacement);
		if (status != 0)
			return -1;
		m68kdec_cat_signed(state, out, M68KDEC_OPERAND_SIZE, displacement);
		m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, "(");
		m68kdec_cat_addr(state, out, M68KDEC_OPERAND_SIZE, reg);
		m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, ")");
		break;
	case M68KDEC_EA_INDEX:
		/* Names the base address register, then reads the extension word. */
		base[0] = '\0';
		m68kdec_cat_addr(state, base, sizeof(base), reg);
		status = m68kdec_index_operand(state, base, out);
		if (status != 0)
			return -1;
		break;
	case M68KDEC_EA_ABSW:
		status = m68kdec_signed_displacement(state, 1, &displacement);
		if (status != 0)
			return -1;
		m68kdec_cat_signed(state, out, M68KDEC_OPERAND_SIZE, displacement);
		m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, ":w");
		break;
	case M68KDEC_EA_ABSL:
		status = m68kdec_signed_displacement(state, 2, &displacement);
		if (status != 0)
			return -1;
		m68kdec_cat_signed(state, out, M68KDEC_OPERAND_SIZE, displacement);
		break;
	case M68KDEC_EA_PCD16:
		status = m68kdec_signed_displacement(state, 1, &displacement);
		if (status != 0)
			return -1;
		m68kdec_cat_signed(state, out, M68KDEC_OPERAND_SIZE, displacement);
		m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, "(%pc)");
		break;
	case M68KDEC_EA_PCINDEX:
		status = m68kdec_index_operand(state, "%pc", out);
		if (status != 0)
			return -1;
		break;
	case M68KDEC_EA_IMM:
		/* Reads the immediate by what the instruction says it holds. */
		m68kdec_cat(state, out, M68KDEC_OPERAND_SIZE, "#");
		if (immediate == M68KDEC_IMM_B) {
			status = m68kdec_fetch16(state, &word_value);
			if (status != 0)
				return -1;
			if ((word_value & 0xFF00U) != 0)
				return -1;
			displacement = (int32_t)word_value;
			if (displacement >= 128)
				displacement -= 256;
			m68kdec_cat_signed(state, out, M68KDEC_OPERAND_SIZE, displacement);
		} else if (immediate == M68KDEC_IMM_W) {
			status = m68kdec_signed_displacement(state, 1, &displacement);
			if (status != 0)
				return -1;
			m68kdec_cat_signed(state, out, M68KDEC_OPERAND_SIZE, displacement);
		} else if (immediate == M68KDEC_IMM_L) {
			status = m68kdec_fetch32(state, &long_value);
			if (status != 0)
				return -1;
			m68kdec_cat_signed(state, out, M68KDEC_OPERAND_SIZE, (int64_t)(int32_t)long_value);
		} else if (immediate == M68KDEC_IMM_FS || immediate == M68KDEC_IMM_FD || immediate == M68KDEC_IMM_FX) {
			if (immediate == M68KDEC_IMM_FS) {
				data_count = 4;
			} else if (immediate == M68KDEC_IMM_FD) {
				data_count = 8;
			} else {
				data_count = 12;
			}
			status = m68kdec_fetch_bytes(state, data_count, data);
			if (status != 0)
				return -1;
			m68kdec_cat_hex_bytes(state, out, M68KDEC_OPERAND_SIZE, data, data_count);
		} else {
			return -1;
		}
		break;
	default:
		return -1;
	}

	/* Succeeded: the operand is written. */
	return 0;
}

/*
 * Appends a register list written as %d0-%d3/%a2.
 *
 * The mask has one bit per register in the order they are written: bits 0 to 7 are d0 to d7 and bits 8 to 15
 * are a0 to a7 (for a floating-point list, bits 0 to 7 are fp0 to fp7 and count is 8).  A run of two or more
 * registers of one class is written as a range; a range does not cross from d7 to a0.
 */
static void
m68kdec_cat_register_list(
	struct m68kdec_state *state,
	char *buffer,
	size_t size,
	unsigned mask,
	unsigned count,
	int floating)
{
	unsigned first;
	unsigned last;
	unsigned index;
	int written;

	/* Walks the registers, writing each run of set bits. */
	written = 0;
	index = 0;
	while (index < count) {
		/* Skips a register that is not in the list. */
		if ((mask & (1U << index)) == 0) {
			index++;
			continue;
		}

		/* Finds the end of the run, stopping at the end of a class. */
		first = index;
		last = index;
		while (last + 1 < count &&
		       (mask & (1U << (last + 1))) != 0 &&
		       (floating || (last + 1) != 8)) {
			last++;
		}

		/* Writes the separator, then the run. */
		if (written)
			m68kdec_cat(state, buffer, size, "/");
		written = 1;
		if (floating) {
			m68kdec_cat_fp(state, buffer, size, first);
		} else if (first < 8) {
			m68kdec_cat_data(state, buffer, size, first);
		} else {
			m68kdec_cat_addr(state, buffer, size, first - 8);
		}
		if (last != first) {
			m68kdec_cat(state, buffer, size, "-");
			if (floating) {
				m68kdec_cat_fp(state, buffer, size, last);
			} else if (last < 8) {
				m68kdec_cat_data(state, buffer, size, last);
			} else {
				m68kdec_cat_addr(state, buffer, size, last - 8);
			}
		}
		index = last + 1;
	}
}

/*
 * Reads ori, andi, subi, addi, eori and cmpi: the size, the immediate and the destination.
 */
static int
m68kdec_shape_imm_ea(
	struct m68kdec_state *state,
	const struct m68kdec_row *row,
	unsigned word)
{
	unsigned size_code;
	unsigned allowed;
	const char *suffix;
	char *immediate;
	char *destination;
	int status;

	/* Takes the size; the value 3 is another instruction. */
	size_code = (word >> 6) & 3U;
	status = m68kdec_size_suffix(size_code, &suffix);
	if (status != 0)
		return -1;
	m68kdec_set_name(state, row->name, suffix);

	/* Chooses the destinations: data alterable, and for cmpi also the program counter modes. */
	allowed = M68KDEC_EA_DALT;
	if (strcmp(row->name, "cmpi") == 0)
		allowed |= M68KDEC_EA_PCD16 | M68KDEC_EA_PCINDEX;

	/* Reads the immediate, which comes first among the extension words. */
	immediate = m68kdec_slot(state, 0);
	status = m68kdec_ea(state, 7, 4, M68KDEC_EA_IMM, m68kdec_immediate_for_size(size_code), immediate);
	if (status != 0)
		return -1;

	/* Reads the destination. */
	destination = m68kdec_slot(state, 1);
	status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, allowed, M68KDEC_IMM_NONE, destination);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads cas: the size from bits 10-9, the register word, then the memory operand.
 *
 * The first word is 0000 1SS0 11 mode register, with SS 01 byte, 10 word and 11 long.  The register word is 0000 000u uu00 0ccc: the update register Du in bits 8-6 and the compare register Dc in bits 2-0, the other bits zero.  The operand is written Dc, Du, ea.  The same first word with the immediate effective address 111:100 is cas2, which this decoder leaves outside its subset.
 *
 * Values referenced: [M68KPRM] 4 CAS and CAS2 (Instruction Format, the size field, the effective address table of the memory alterable modes, the Du and Dc fields).
 */
static int
m68kdec_shape_cas(
	struct m68kdec_state *state,
	const struct m68kdec_row *row,
	unsigned word)
{
	unsigned size_code;
	unsigned extension;
	const char *suffix;
	char *compare;
	char *update;
	char *operand;
	int status;

	/* Takes the size: the codes 01, 10 and 11 of bits 10-9 are byte, word and long. */
	size_code = ((word >> 9) & 3U) - 1U;
	status = m68kdec_size_suffix(size_code, &suffix);
	if (status != 0)
		return -1;
	m68kdec_set_name(state, row->name, suffix);

	/* Reads the register word, whose fixed bits must be zero. */
	status = m68kdec_fetch16(state, &extension);
	if (status != 0)
		return -1;
	if ((extension & 0xFE38U) != 0)
		return -1;

	/* Writes the compare register, then the update register. */
	compare = m68kdec_slot(state, 0);
	m68kdec_cat_data(state, compare, M68KDEC_OPERAND_SIZE, extension & 7U);
	update = m68kdec_slot(state, 1);
	m68kdec_cat_data(state, update, M68KDEC_OPERAND_SIZE, (extension >> 6) & 7U);

	/* Reads the memory operand: only the memory alterable modes are allowed, which also leaves the cas2 word out. */
	operand = m68kdec_slot(state, 2);
	status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, M68KDEC_EA_MALT, M68KDEC_IMM_NONE, operand);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads btst, bchg, bclr and bset with the bit number in a data register or in an extension word.
 */
static int
m68kdec_shape_bit(
	struct m68kdec_state *state,
	unsigned word,
	int dynamic)
{
	unsigned type;
	unsigned allowed;
	unsigned bit;
	char *source;
	char *destination;
	int status;

	/* Names the operation by the type field. */
	type = (word >> 6) & 3U;
	m68kdec_set_name(state, m68kdec_bit_name[type], NULL);

	/* Chooses the destinations: btst reads, so it takes the data modes, and the others write. */
	if (type == 0) {
		allowed = M68KDEC_EA_DATA;
	} else {
		allowed = M68KDEC_EA_DALT;
	}

	/* Reads the bit number. */
	source = m68kdec_slot(state, 0);
	if (dynamic) {
		m68kdec_cat_data(state, source, M68KDEC_OPERAND_SIZE, (word >> 9) & 7U);
	} else {
		/* A static bit number is a word whose high byte is zero; the destination is not an immediate. */
		allowed &= ~M68KDEC_EA_IMM;
		status = m68kdec_fetch16(state, &bit);
		if (status != 0)
			return -1;
		if ((bit & 0xFF00U) != 0)
			return -1;
		m68kdec_cat(state, source, M68KDEC_OPERAND_SIZE, "#");
		m68kdec_cat_signed(state, source, M68KDEC_OPERAND_SIZE, (int64_t)bit);
	}

	/* Reads the destination; an immediate destination of the dynamic form is a byte. */
	destination = m68kdec_slot(state, 1);
	status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, allowed, M68KDEC_IMM_B, destination);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads move and movea: the source, then the destination, each with its own extension words.
 */
static int
m68kdec_shape_move(
	struct m68kdec_state *state,
	unsigned word)
{
	unsigned size_code;
	unsigned source_allowed;
	unsigned destination_mode;
	char *source;
	char *destination;
	int status;

	/* Takes the size from bits 13-12, where the codes are 1 for byte, 3 for word and 2 for long. */
	if (((word >> 12) & 3U) == 1) {
		size_code = 0;
	} else if (((word >> 12) & 3U) == 3) {
		size_code = 1;
	} else {
		size_code = 2;
	}

	/* An address register is not a byte source. */
	source_allowed = M68KDEC_EA_ALL;
	if (size_code == 0)
		source_allowed &= ~M68KDEC_EA_AN;

	/* Names the instruction: a destination that is an address register makes it movea, which has no byte form. */
	destination_mode = (word >> 6) & 7U;
	if (destination_mode == 1) {
		if (size_code == 0)
			return -1;
		m68kdec_set_name(state, "movea", size_code == 1 ? ".w" : ".l");
	} else {
		m68kdec_set_name(state, "move", size_code == 0 ? ".b" : (size_code == 1 ? ".w" : ".l"));
	}

	/* Reads the source. */
	source = m68kdec_slot(state, 0);
	status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, source_allowed, m68kdec_immediate_for_size(size_code), source);
	if (status != 0)
		return -1;

	/* Reads the destination, whose register field comes before its mode field. */
	destination = m68kdec_slot(state, 1);
	if (destination_mode == 1) {
		m68kdec_cat_addr(state, destination, M68KDEC_OPERAND_SIZE, (word >> 9) & 7U);
	} else {
		status = m68kdec_ea(state, destination_mode, (word >> 9) & 7U, M68KDEC_EA_DALT, M68KDEC_IMM_NONE, destination);
		if (status != 0)
			return -1;
	}

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads clr, neg, negx, not and tst: the size and one operand.
 */
static int
m68kdec_shape_ea_sized(
	struct m68kdec_state *state,
	const struct m68kdec_row *row,
	unsigned word)
{
	unsigned size_code;
	unsigned allowed;
	const char *suffix;
	char *operand;
	int status;

	/* Takes the size; the value 3 is another instruction. */
	size_code = (word >> 6) & 3U;
	status = m68kdec_size_suffix(size_code, &suffix);
	if (status != 0)
		return -1;
	m68kdec_set_name(state, row->name, suffix);

	/* tst reads, so it takes every mode (an address register only for a word or a long word); the others write. */
	if (strcmp(row->name, "tst") == 0) {
		allowed = M68KDEC_EA_ALL;
		if (size_code == 0)
			allowed &= ~M68KDEC_EA_AN;
	} else {
		allowed = M68KDEC_EA_DALT;
	}

	/* Reads the operand. */
	operand = m68kdec_slot(state, 0);
	status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, allowed, m68kdec_immediate_for_size(size_code), operand);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads ext, swap, link, unlk, trap, jsr, jmp, pea and lea.
 */
static int
m68kdec_shape_misc(
	struct m68kdec_state *state,
	const struct m68kdec_row *row,
	unsigned word)
{
	char *operand;
	char *second;
	int32_t displacement;
	int status;

	/* Writes the mnemonic. */
	m68kdec_set_name(state, row->name, NULL);

	/* Reads the operands by the shape. */
	switch (row->shape) {
	case M68KDEC_S_EXT:
	case M68KDEC_S_SWAP:
		operand = m68kdec_slot(state, 0);
		m68kdec_cat_data(state, operand, M68KDEC_OPERAND_SIZE, word & 7U);
		break;
	case M68KDEC_S_UNLK:
		operand = m68kdec_slot(state, 0);
		m68kdec_cat_addr(state, operand, M68KDEC_OPERAND_SIZE, word & 7U);
		break;
	case M68KDEC_S_LINK_W:
	case M68KDEC_S_LINK_L:
		operand = m68kdec_slot(state, 0);
		m68kdec_cat_addr(state, operand, M68KDEC_OPERAND_SIZE, word & 7U);
		status = m68kdec_signed_displacement(state, row->shape == M68KDEC_S_LINK_W ? 1U : 2U, &displacement);
		if (status != 0)
			return -1;
		second = m68kdec_slot(state, 1);
		m68kdec_cat(state, second, M68KDEC_OPERAND_SIZE, "#");
		m68kdec_cat_signed(state, second, M68KDEC_OPERAND_SIZE, displacement);
		break;
	case M68KDEC_S_TRAP:
		operand = m68kdec_slot(state, 0);
		m68kdec_cat(state, operand, M68KDEC_OPERAND_SIZE, "#");
		m68kdec_cat_signed(state, operand, M68KDEC_OPERAND_SIZE, (int64_t)(word & 15U));
		break;
	case M68KDEC_S_EA_CTRL:
		operand = m68kdec_slot(state, 0);
		status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, M68KDEC_EA_CTRL, M68KDEC_IMM_NONE, operand);
		if (status != 0)
			return -1;
		break;
	case M68KDEC_S_LEA:
		operand = m68kdec_slot(state, 0);
		status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, M68KDEC_EA_CTRL, M68KDEC_IMM_NONE, operand);
		if (status != 0)
			return -1;
		second = m68kdec_slot(state, 1);
		m68kdec_cat_addr(state, second, M68KDEC_OPERAND_SIZE, (word >> 9) & 7U);
		break;
	default:
		return -1;
	}

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads movem: the register mask comes before the addressing mode's extension words.
 *
 * Values referenced: [M68KPRM] MOVEM page of 4 (dr, size, the mask bit order for control and postincrement modes and the reversed order for predecrement).
 */
static int
m68kdec_shape_movem(
	struct m68kdec_state *state,
	unsigned word)
{
	unsigned mask;
	unsigned normal;
	unsigned allowed;
	unsigned mode;
	unsigned index;
	int to_registers;
	char *list;
	char *memory;
	int status;

	/* Names the instruction by its size bit. */
	m68kdec_set_name(state, "movem", (word & 0x0040U) != 0 ? ".l" : ".w");

	/* Reads the register mask. */
	status = m68kdec_fetch16(state, &mask);
	if (status != 0)
		return -1;

	/* Refuses an empty list. */
	if (mask == 0)
		return -1;

	/* Chooses the addressing modes by the direction: memory to registers or registers to memory. */
	mode = (word >> 3) & 7U;
	to_registers = (word & 0x0400U) != 0;
	if (to_registers) {
		allowed = M68KDEC_EA_CTRL | M68KDEC_EA_POSTINC;
	} else {
		allowed = M68KDEC_EA_CTRL_ALT | M68KDEC_EA_PREDEC;
	}

	/* Puts the mask in register order: the predecrement mode stores it reversed. */
	normal = mask;
	if (mode == 4 && !to_registers) {
		normal = 0;
		for (index = 0;
		     index < 16;
		     index++) {
			if ((mask & (1U << index)) != 0)
				normal |= 1U << (15 - index);
		}
	}

	/* Reads the memory operand. */
	memory = m68kdec_slot(state, to_registers ? 0U : 1U);
	status = m68kdec_ea(state, mode, word & 7U, allowed, M68KDEC_IMM_NONE, memory);
	if (status != 0)
		return -1;

	/* Writes the register list. */
	list = m68kdec_slot(state, to_registers ? 1U : 0U);
	m68kdec_cat_register_list(state, list, M68KDEC_OPERAND_SIZE, normal, 16, 0);

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads the long multiplications and divisions, whose extension word names the registers.
 *
 * Values referenced: [M68KPRM] MULU, MULS, DIVU and DIVS pages of 4 and the instruction formats of 8 (the register Dl or Dq in bits 14-12, the signed bit 11, the size bit 10 and the register Dh or Dr in bits 2-0).
 */
static int
m68kdec_shape_muldiv_l(
	struct m68kdec_state *state,
	unsigned word,
	int divide)
{
	unsigned extension;
	unsigned first;
	unsigned second;
	int is_signed;
	int wide;
	char *source;
	char *destination;
	int status;

	/* Reads the extension word. */
	status = m68kdec_fetch16(state, &extension);
	if (status != 0)
		return -1;

	/* Refuses reserved bits: bit 15 and bits 9-3. */
	if ((extension & 0x8000U) != 0)
		return -1;
	if ((extension & 0x03F8U) != 0)
		return -1;

	/* Takes the fields. */
	first = (extension >> 12) & 7U;
	second = extension & 7U;
	is_signed = (extension & 0x0800U) != 0;
	wide = (extension & 0x0400U) != 0;

	/* A multiplication to a long word has no second register. */
	if (!divide && !wide && second != 0)
		return -1;

	/* Names the instruction. */
	if (divide) {
		if (!wide && first != second) {
			m68kdec_set_name(state, is_signed ? "divsl" : "divul", ".l");
		} else {
			m68kdec_set_name(state, is_signed ? "divs" : "divu", ".l");
		}
	} else {
		m68kdec_set_name(state, is_signed ? "muls" : "mulu", ".l");
	}

	/* Reads the source. */
	source = m68kdec_slot(state, 0);
	status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, M68KDEC_EA_DATA, M68KDEC_IMM_L, source);
	if (status != 0)
		return -1;

	/* Writes the destination: one register, or a pair written high part first (Dh:Dl, Dr:Dq). */
	destination = m68kdec_slot(state, 1);
	if (divide) {
		if (wide || first != second) {
			m68kdec_cat_data(state, destination, M68KDEC_OPERAND_SIZE, second);
			m68kdec_cat(state, destination, M68KDEC_OPERAND_SIZE, ":");
		}
		m68kdec_cat_data(state, destination, M68KDEC_OPERAND_SIZE, first);
	} else {
		if (wide) {
			m68kdec_cat_data(state, destination, M68KDEC_OPERAND_SIZE, second);
			m68kdec_cat(state, destination, M68KDEC_OPERAND_SIZE, ":");
		}
		m68kdec_cat_data(state, destination, M68KDEC_OPERAND_SIZE, first);
	}

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads muls.w, mulu.w, divs.w and divu.w: a word source and a data register.
 */
static int
m68kdec_shape_muldiv_w(
	struct m68kdec_state *state,
	const struct m68kdec_row *row,
	unsigned word)
{
	char *source;
	char *destination;
	int status;

	/* Names the instruction. */
	m68kdec_set_name(state, row->name, ".w");

	/* Reads the source. */
	source = m68kdec_slot(state, 0);
	status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, M68KDEC_EA_DATA, M68KDEC_IMM_W, source);
	if (status != 0)
		return -1;

	/* Writes the destination register. */
	destination = m68kdec_slot(state, 1);
	m68kdec_cat_data(state, destination, M68KDEC_OPERAND_SIZE, (word >> 9) & 7U);

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads addq, subq, the conditional set, the decrement and branch, the branches and moveq.
 */
static int
m68kdec_shape_quick_and_branch(
	struct m68kdec_state *state,
	const struct m68kdec_row *row,
	unsigned word)
{
	unsigned size_code;
	unsigned quick;
	unsigned condition;
	unsigned low;
	int32_t displacement;
	unsigned allowed;
	const char *suffix;
	char stem[8];
	char *first;
	char *second;
	int status;

	/* Reads by the shape. */
	switch (row->shape) {
	case M68KDEC_S_ADDQ:
		/* The size is 0, 1 or 2 (the value 3 belongs to the conditional set); the data 0 means 8. */
		size_code = (word >> 6) & 3U;
		status = m68kdec_size_suffix(size_code, &suffix);
		if (status != 0)
			return -1;
		m68kdec_set_name(state, row->name, suffix);
		quick = (word >> 9) & 7U;
		if (quick == 0)
			quick = 8;
		allowed = M68KDEC_EA_ALT;
		if (size_code == 0)
			allowed &= ~M68KDEC_EA_AN;
		first = m68kdec_slot(state, 0);
		m68kdec_cat(state, first, M68KDEC_OPERAND_SIZE, "#");
		m68kdec_cat_signed(state, first, M68KDEC_OPERAND_SIZE, (int64_t)quick);
		second = m68kdec_slot(state, 1);
		status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, allowed, M68KDEC_IMM_NONE, second);
		if (status != 0)
			return -1;
		break;
	case M68KDEC_S_SCC:
		condition = (word >> 8) & 15U;
		stem[0] = '\0';
		strcpy(stem, "s");
		strcat(stem, m68kdec_condition_name[condition]);
		m68kdec_set_name(state, stem, NULL);
		first = m68kdec_slot(state, 0);
		status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, M68KDEC_EA_DALT, M68KDEC_IMM_NONE, first);
		if (status != 0)
			return -1;
		break;
	case M68KDEC_S_DBCC:
		condition = (word >> 8) & 15U;
		strcpy(stem, "db");
		strcat(stem, m68kdec_condition_name[condition]);
		m68kdec_set_name(state, stem, NULL);
		first = m68kdec_slot(state, 0);
		m68kdec_cat_data(state, first, M68KDEC_OPERAND_SIZE, word & 7U);
		status = m68kdec_signed_displacement(state, 1, &displacement);
		if (status != 0)
			return -1;
		second = m68kdec_slot(state, 1);
		m68kdec_cat_target(state, second, M68KDEC_OPERAND_SIZE, (int64_t)displacement);
		break;
	case M68KDEC_S_BCC:
		/* Names the branch: the conditions 0 and 1 are bra and bsr. */
		condition = (word >> 8) & 15U;
		if (condition == 0) {
			strcpy(stem, "bra");
		} else if (condition == 1) {
			strcpy(stem, "bsr");
		} else {
			strcpy(stem, "b");
			strcat(stem, m68kdec_condition_name[condition]);
		}

		/* Reads the displacement: in the low byte, or in the word or long word that follows when the byte is 0 or 0xFF. */
		low = word & 0xFFU;
		if (low == 0) {
			m68kdec_set_name(state, stem, ".w");
			status = m68kdec_signed_displacement(state, 1, &displacement);
			if (status != 0)
				return -1;
		} else if (low == 0xFFU) {
			m68kdec_set_name(state, stem, ".l");
			status = m68kdec_signed_displacement(state, 2, &displacement);
			if (status != 0)
				return -1;
		} else {
			m68kdec_set_name(state, stem, ".s");
			displacement = (int32_t)low;
			if (displacement >= 128)
				displacement -= 256;
		}
		first = m68kdec_slot(state, 0);
		m68kdec_cat_target(state, first, M68KDEC_OPERAND_SIZE, (int64_t)displacement);
		break;
	case M68KDEC_S_MOVEQ:
		/* The value is the low byte, sign-extended to a long word. */
		m68kdec_set_name(state, row->name, NULL);
		displacement = (int32_t)(word & 0xFFU);
		if (displacement >= 128)
			displacement -= 256;
		first = m68kdec_slot(state, 0);
		m68kdec_cat(state, first, M68KDEC_OPERAND_SIZE, "#");
		m68kdec_cat_signed(state, first, M68KDEC_OPERAND_SIZE, (int64_t)displacement);
		second = m68kdec_slot(state, 1);
		m68kdec_cat_data(state, second, M68KDEC_OPERAND_SIZE, (word >> 9) & 7U);
		break;
	default:
		return -1;
	}

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads add, sub, and, or, adda, suba, cmpa, addx, subx, cmp and eor.
 */
static int
m68kdec_shape_alu(
	struct m68kdec_state *state,
	const struct m68kdec_row *row,
	unsigned word)
{
	unsigned size_code;
	unsigned source_allowed;
	unsigned reg;
	const char *suffix;
	char *first;
	char *second;
	int status;

	/* Takes the register field, which is the data or address register of the operation. */
	reg = (word >> 9) & 7U;

	/* The address-register forms take a word or a long word by bit 8, and the source is any mode. */
	if (row->shape == M68KDEC_S_ALUA) {
		m68kdec_set_name(state, row->name, (word & 0x0100U) != 0 ? ".l" : ".w");
		first = m68kdec_slot(state, 0);
		status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, M68KDEC_EA_ALL, (word & 0x0100U) != 0 ? M68KDEC_IMM_L : M68KDEC_IMM_W, first);
		if (status != 0)
			return -1;
		second = m68kdec_slot(state, 1);
		m68kdec_cat_addr(state, second, M68KDEC_OPERAND_SIZE, reg);
		return 0;
	}

	/* The other forms have the size in bits 7-6. */
	size_code = (word >> 6) & 3U;
	status = m68kdec_size_suffix(size_code, &suffix);
	if (status != 0)
		return -1;
	m68kdec_set_name(state, row->name, suffix);

	/* The extended forms take two data registers or two predecremented address registers; the destination register is in bits 11-9. */
	if (row->shape == M68KDEC_S_ALUX) {
		first = m68kdec_slot(state, 0);
		second = m68kdec_slot(state, 1);
		if ((word & 0x0008U) == 0) {
			m68kdec_cat_data(state, first, M68KDEC_OPERAND_SIZE, word & 7U);
			m68kdec_cat_data(state, second, M68KDEC_OPERAND_SIZE, reg);
		} else {
			m68kdec_cat(state, first, M68KDEC_OPERAND_SIZE, "-(");
			m68kdec_cat_addr(state, first, M68KDEC_OPERAND_SIZE, word & 7U);
			m68kdec_cat(state, first, M68KDEC_OPERAND_SIZE, ")");
			m68kdec_cat(state, second, M68KDEC_OPERAND_SIZE, "-(");
			m68kdec_cat_addr(state, second, M68KDEC_OPERAND_SIZE, reg);
			m68kdec_cat(state, second, M68KDEC_OPERAND_SIZE, ")");
		}
		return 0;
	}

	/* eor writes a data register's value to an ea. */
	if (row->shape == M68KDEC_S_EOR) {
		first = m68kdec_slot(state, 0);
		m68kdec_cat_data(state, first, M68KDEC_OPERAND_SIZE, reg);
		second = m68kdec_slot(state, 1);
		status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, M68KDEC_EA_DALT, M68KDEC_IMM_NONE, second);
		if (status != 0)
			return -1;
		return 0;
	}

	/* Chooses the sources: add, sub and cmp take an address register for a word or a long word; and and or never. */
	if ((row->flags & M68KDEC_F_SOURCE_AN) != 0 || row->shape == M68KDEC_S_CMP) {
		source_allowed = M68KDEC_EA_ALL;
		if (size_code == 0)
			source_allowed &= ~M68KDEC_EA_AN;
	} else {
		source_allowed = M68KDEC_EA_DATA;
	}

	/* Reads the form with the data register as the destination: bit 8 is clear. */
	if (row->shape == M68KDEC_S_CMP || (word & 0x0100U) == 0) {
		first = m68kdec_slot(state, 0);
		status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, source_allowed, m68kdec_immediate_for_size(size_code), first);
		if (status != 0)
			return -1;
		second = m68kdec_slot(state, 1);
		m68kdec_cat_data(state, second, M68KDEC_OPERAND_SIZE, reg);
		return 0;
	}

	/* Reads the form with the data register as the source and a memory destination. */
	first = m68kdec_slot(state, 0);
	m68kdec_cat_data(state, first, M68KDEC_OPERAND_SIZE, reg);
	second = m68kdec_slot(state, 1);
	status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, M68KDEC_EA_MALT, M68KDEC_IMM_NONE, second);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads the shifts and rotates, on a register by an immediate or register count, or on a word in memory.
 *
 * Values referenced: [M68KPRM] 8.1.7 (the count/register, dr and i/r fields) and the instruction formats of ASL, ASR, LSL, LSR, ROXL, ROXR, ROL and ROR in 8.
 */
static int
m68kdec_shape_shift(
	struct m68kdec_state *state,
	unsigned word,
	int memory)
{
	unsigned type;
	unsigned direction;
	unsigned count;
	unsigned size_code;
	const char *suffix;
	char *first;
	char *second;
	int status;

	/* Takes the direction, which is bit 8 for both forms. */
	direction = (word >> 8) & 1U;

	/* Reads the memory form: one operand, a word. */
	if (memory) {
		type = (word >> 9) & 3U;
		m68kdec_set_name(state, m68kdec_shift_name[type][direction], ".w");
		first = m68kdec_slot(state, 0);
		status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, M68KDEC_EA_MALT, M68KDEC_IMM_NONE, first);
		if (status != 0)
			return -1;
		return 0;
	}

	/* Takes the size; the value 3 is the memory form or a bit field instruction. */
	size_code = (word >> 6) & 3U;
	status = m68kdec_size_suffix(size_code, &suffix);
	if (status != 0)
		return -1;

	/* Names the instruction by the type in bits 4-3. */
	type = (word >> 3) & 3U;
	m68kdec_set_name(state, m68kdec_shift_name[type][direction], suffix);

	/* Writes the count: an immediate of 1 to 8 (0 means 8), or a data register. */
	first = m68kdec_slot(state, 0);
	if ((word & 0x0020U) == 0) {
		count = (word >> 9) & 7U;
		if (count == 0)
			count = 8;
		m68kdec_cat(state, first, M68KDEC_OPERAND_SIZE, "#");
		m68kdec_cat_signed(state, first, M68KDEC_OPERAND_SIZE, (int64_t)count);
	} else {
		m68kdec_cat_data(state, first, M68KDEC_OPERAND_SIZE, (word >> 9) & 7U);
	}

	/* Writes the register that is shifted. */
	second = m68kdec_slot(state, 1);
	m68kdec_cat_data(state, second, M68KDEC_OPERAND_SIZE, word & 7U);

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads a coprocessor instruction of the floating-point unit (coprocessor id 1).
 */
static int
m68kdec_fpu(
	struct m68kdec_state *state,
	unsigned word)
{
	unsigned command;
	unsigned kind;
	int status;

	/* Refuses every coprocessor but the floating-point unit, whose id is 1 in bits 11-9. */
	if (((word >> 9) & 7U) != 1)
		return -1;

	/* Selects the instruction class by the type field in bits 8-6. */
	kind = (word >> 6) & 7U;
	if (kind == 0) {
		/* The general class: the command word decides. */
		status = m68kdec_fetch16(state, &command);
		if (status != 0)
			return -1;
		switch (command >> 13) {
		case 0:
		case 2:
			return m68kdec_fpu_arithmetic(state, word, command);
		case 3:
			return m68kdec_fpu_move_out(state, word, command);
		case 4:
		case 5:
			return m68kdec_fpu_control(state, word, command);
		case 6:
		case 7:
			return m68kdec_fpu_movem(state, word, command);
		default:
			return -1;
		}
	}
	if (kind == 1)
		return m68kdec_fpu_scc(state, word);
	if (kind == 2 || kind == 3)
		return m68kdec_fpu_branch(state, word);

	/* Refuses save and restore. */
	return -1;
}

/*
 * Reads the floating-point arithmetic instructions and the moves into a floating-point register.
 *
 * Values referenced: [M68KPRM] 8.1.3 to 8.1.5 (the R/M field, the source specifier and the destination register), the instruction formats of FMOVE, FMOVECR and the arithmetic instructions in 8, and the effective address tables of the pages in 5 (data addressing modes, a data register only for byte, word, long and single).
 */
static int
m68kdec_fpu_arithmetic(
	struct m68kdec_state *state,
	unsigned word,
	unsigned command)
{
	const struct m68kdec_fp_op *op;
	unsigned opmode;
	unsigned format;
	unsigned allowed;
	unsigned immediate;
	char letter[3];
	char *first;
	char *second;
	size_t index;
	size_t count;
	int memory_source;
	int status;

	/* Takes the fields of the command word. */
	opmode = command & 0x7FU;
	memory_source = (command & 0x4000U) != 0;
	format = (command >> 10) & 7U;

	/* Reads the move of a constant from the constant ROM: the format field 7 with the memory source bit. */
	if (memory_source && format == 7) {
		if ((word & 0x3FU) != 0)
			return -1;
		m68kdec_set_name(state, "fmovecr", ".x");
		first = m68kdec_slot(state, 0);
		m68kdec_cat(state, first, M68KDEC_OPERAND_SIZE, "#");
		m68kdec_cat_signed(state, first, M68KDEC_OPERAND_SIZE, (int64_t)opmode);
		second = m68kdec_slot(state, 1);
		m68kdec_cat_fp(state, second, M68KDEC_OPERAND_SIZE, (command >> 7) & 7U);
		return 0;
	}

	/* Finds the operation by its opmode. */
	op = NULL;
	count = sizeof(m68kdec_fp_ops) / sizeof(m68kdec_fp_ops[0]);
	for (index = 0;
	     index < count;
	     index++) {
		if (m68kdec_fp_ops[index].opmode == opmode) {
			op = &m68kdec_fp_ops[index];
			break;
		}
	}
	if (op == NULL)
		return -1;

	/* A test has no destination, so its destination field must be zero. */
	if (op->form == 1 && ((command >> 7) & 7U) != 0)
		return -1;

	/* Names the instruction with the format letter, which is x for a register source. */
	letter[0] = '.';
	letter[1] = 'x';
	letter[2] = '\0';
	if (memory_source) {
		if (m68kdec_fp_format_letter[format] == ' ')
			return -1;
		letter[1] = m68kdec_fp_format_letter[format];
	}
	m68kdec_set_name(state, op->name, letter);

	/* Reads the source: a floating-point register, or an effective address of the format. */
	first = m68kdec_slot(state, 0);
	if (!memory_source) {
		if ((word & 0x3FU) != 0)
			return -1;
		m68kdec_cat_fp(state, first, M68KDEC_OPERAND_SIZE, format);
	} else {
		allowed = M68KDEC_EA_DATA;
		if (format == 2 || format == 5)
			allowed &= ~M68KDEC_EA_DN;
		if (format == 0) {
			immediate = M68KDEC_IMM_L;
		} else if (format == 1) {
			immediate = M68KDEC_IMM_FS;
		} else if (format == 2) {
			immediate = M68KDEC_IMM_FX;
		} else if (format == 4) {
			immediate = M68KDEC_IMM_W;
		} else if (format == 5) {
			immediate = M68KDEC_IMM_FD;
		} else {
			immediate = M68KDEC_IMM_B;
		}
		status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, allowed, immediate, first);
		if (status != 0)
			return -1;
	}

	/* A test has the source only. */
	if (op->form == 1)
		return 0;

	/* Writes the destination register; sincos writes the cosine register before the sine register. */
	second = m68kdec_slot(state, 1);
	if (op->form == 2) {
		m68kdec_cat_fp(state, second, M68KDEC_OPERAND_SIZE, command & 7U);
		m68kdec_cat(state, second, M68KDEC_OPERAND_SIZE, ":");
	}
	m68kdec_cat_fp(state, second, M68KDEC_OPERAND_SIZE, (command >> 7) & 7U);

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads fmove of a floating-point register to an effective address.
 */
static int
m68kdec_fpu_move_out(
	struct m68kdec_state *state,
	unsigned word,
	unsigned command)
{
	unsigned format;
	unsigned allowed;
	char letter[3];
	char *first;
	char *second;
	int status;

	/* Refuses the packed decimal formats and a nonzero k-factor field. */
	format = (command >> 10) & 7U;
	if (m68kdec_fp_format_letter[format] == ' ')
		return -1;
	if ((command & 0x7FU) != 0)
		return -1;

	/* Names the instruction. */
	letter[0] = '.';
	letter[1] = m68kdec_fp_format_letter[format];
	letter[2] = '\0';
	m68kdec_set_name(state, "fmove", letter);

	/* Writes the source register. */
	first = m68kdec_slot(state, 0);
	m68kdec_cat_fp(state, first, M68KDEC_OPERAND_SIZE, (command >> 7) & 7U);

	/* Reads the destination: data alterable, and a data register only for the integer formats and single. */
	allowed = M68KDEC_EA_DALT;
	if (format == 2 || format == 5)
		allowed &= ~M68KDEC_EA_DN;
	second = m68kdec_slot(state, 1);
	status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, allowed, M68KDEC_IMM_NONE, second);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads fmove and fmovem of the floating-point control registers.
 *
 * Values referenced: [M68KPRM] FMOVE and FMOVEM pages of 5 (system control registers; the register select bits 12 to 10 are FPCR, FPSR, FPIAR; one register is a fmove, a data register is allowed for one register and an address register only for FPIAR alone).
 */
static int
m68kdec_fpu_control(
	struct m68kdec_state *state,
	unsigned word,
	unsigned command)
{
	unsigned select;
	unsigned count;
	unsigned allowed;
	int to_memory;
	char *list;
	char *memory;
	int status;

	/* Takes the register select bits and refuses the reserved bits. */
	select = (command >> 10) & 7U;
	if ((command & 0x03FFU) != 0)
		return -1;
	if (select == 0)
		return -1;
	to_memory = (command & 0x2000U) != 0;

	/* Counts the registers. */
	count = ((select >> 2) & 1U) + ((select >> 1) & 1U) + (select & 1U);

	/* Chooses the addressing modes. */
	if (count == 1) {
		if (to_memory) {
			allowed = M68KDEC_EA_ALT;
		} else {
			allowed = M68KDEC_EA_ALL;
		}
		if (select != 1)
			allowed &= ~M68KDEC_EA_AN;
	} else if (to_memory) {
		allowed = M68KDEC_EA_CTRL_ALT | M68KDEC_EA_PREDEC;
	} else {
		allowed = M68KDEC_EA_CTRL | M68KDEC_EA_POSTINC;
	}

	/* Names the instruction: one register is a move. */
	m68kdec_set_name(state, count == 1 ? "fmove" : "fmovem", ".l");

	/* Writes the register list, in the order control, status, instruction address. */
	list = m68kdec_slot(state, to_memory ? 0U : 1U);
	if ((select & 4U) != 0)
		m68kdec_cat(state, list, M68KDEC_OPERAND_SIZE, "%fpcr");
	if ((select & 2U) != 0) {
		if (list[0] != '\0')
			m68kdec_cat(state, list, M68KDEC_OPERAND_SIZE, "/");
		m68kdec_cat(state, list, M68KDEC_OPERAND_SIZE, "%fpsr");
	}
	if ((select & 1U) != 0) {
		if (list[0] != '\0')
			m68kdec_cat(state, list, M68KDEC_OPERAND_SIZE, "/");
		m68kdec_cat(state, list, M68KDEC_OPERAND_SIZE, "%fpiar");
	}

	/* Reads the memory operand, where an immediate is a long word. */
	memory = m68kdec_slot(state, to_memory ? 1U : 0U);
	status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, allowed, M68KDEC_IMM_L, memory);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads fmovem of floating-point data registers, with a static or a dynamic list.
 *
 * Values referenced: [M68KPRM] FMOVEM (data registers) page of 5 (the dr and mode fields, the register list formats for predecrement and for postincrement or control, and the dynamic list in a data register).
 */
static int
m68kdec_fpu_movem(
	struct m68kdec_state *state,
	unsigned word,
	unsigned command)
{
	unsigned list_mode;
	unsigned ea_mode;
	unsigned mask;
	unsigned normal;
	unsigned allowed;
	unsigned index;
	int to_memory;
	int dynamic;
	int predecrement;
	char *list;
	char *memory;
	int status;

	/* Takes the fields and refuses the reserved bits 10-8. */
	if ((command & 0x0700U) != 0)
		return -1;
	to_memory = (command & 0x2000U) != 0;
	list_mode = (command >> 11) & 3U;
	dynamic = (list_mode & 1U) != 0;
	predecrement = (list_mode & 2U) == 0;
	ea_mode = (word >> 3) & 7U;

	/* The predecrement list goes with the predecrement mode only, and only to memory. */
	if (predecrement) {
		if (!to_memory)
			return -1;
		if (ea_mode != 4)
			return -1;
		allowed = M68KDEC_EA_PREDEC;
	} else if (to_memory) {
		allowed = M68KDEC_EA_CTRL_ALT;
	} else {
		allowed = M68KDEC_EA_CTRL | M68KDEC_EA_POSTINC;
	}

	/* Writes the list: a data register for a dynamic list, else the mask in register order. */
	list = m68kdec_slot(state, to_memory ? 0U : 1U);
	if (dynamic) {
		if ((command & 0x008FU) != 0)
			return -1;
		m68kdec_cat_data(state, list, M68KDEC_OPERAND_SIZE, (command >> 4) & 7U);
	} else {
		mask = command & 0xFFU;
		if (mask == 0)
			return -1;
		normal = 0;
		for (index = 0;
		     index < 8;
		     index++) {
			if (predecrement) {
				if ((mask & (1U << index)) != 0)
					normal |= 1U << index;
			} else {
				if ((mask & (1U << (7 - index))) != 0)
					normal |= 1U << index;
			}
		}
		m68kdec_cat_register_list(state, list, M68KDEC_OPERAND_SIZE, normal, 8, 1);
	}

	/* Names the instruction. */
	m68kdec_set_name(state, "fmovem", ".x");

	/* Reads the memory operand. */
	memory = m68kdec_slot(state, to_memory ? 1U : 0U);
	status = m68kdec_ea(state, ea_mode, word & 7U, allowed, M68KDEC_IMM_NONE, memory);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads the floating-point conditional set; the decrement and branch and the trap are refused.
 */
static int
m68kdec_fpu_scc(
	struct m68kdec_state *state,
	unsigned word)
{
	unsigned predicate;
	char stem[8];
	char *operand;
	int status;

	/* Refuses the decrement and branch (mode 1) and the trap on condition (mode 7 with register 2 to 4). */
	if (((word >> 3) & 7U) == 1)
		return -1;
	if (((word >> 3) & 7U) == 7 && (word & 7U) >= 2 && (word & 7U) <= 4)
		return -1;

	/* Reads the predicate word, whose upper bits and bit 5 are zero. */
	status = m68kdec_fetch16(state, &predicate);
	if (status != 0)
		return -1;
	if ((predicate & 0xFFE0U) != 0)
		return -1;

	/* Names the instruction by the predicate. */
	strcpy(stem, "fs");
	strcat(stem, m68kdec_fp_condition_name[predicate & 31U]);
	m68kdec_set_name(state, stem, NULL);

	/* Reads the destination byte. */
	operand = m68kdec_slot(state, 0);
	status = m68kdec_ea(state, (word >> 3) & 7U, word & 7U, M68KDEC_EA_DALT, M68KDEC_IMM_NONE, operand);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Reads the floating-point branch with a word or long displacement, and the no-operation word pair.
 */
static int
m68kdec_fpu_branch(
	struct m68kdec_state *state,
	unsigned word)
{
	unsigned predicate;
	int is_long;
	int32_t displacement;
	char stem[8];
	char *operand;
	int status;

	/* Takes the predicate; bit 5 is reserved. */
	predicate = word & 0x3FU;
	if ((predicate & 0x20U) != 0)
		return -1;
	is_long = (word & 0x0040U) != 0;

	/* Reads the displacement. */
	status = m68kdec_signed_displacement(state, is_long ? 2U : 1U, &displacement);
	if (status != 0)
		return -1;

	/* Writes the no-operation instruction, which is a false branch by a word displacement of zero. */
	if (predicate == 0 && !is_long && displacement == 0) {
		m68kdec_set_name(state, "fnop", NULL);
		return 0;
	}

	/* Names the instruction by the predicate and the displacement size. */
	strcpy(stem, "fb");
	strcat(stem, m68kdec_fp_condition_name[predicate]);
	m68kdec_set_name(state, stem, is_long ? ".l" : ".w");

	/* Writes the target. */
	operand = m68kdec_slot(state, 0);
	m68kdec_cat_target(state, operand, M68KDEC_OPERAND_SIZE, (int64_t)displacement);

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Writes the text of the decoded instruction into the caller's buffer: 0, or -1 when it does not fit text_size.
 */
static int
m68kdec_compose(
	const struct m68kdec_state *state,
	char *text,
	size_t text_size)
{
	char line[M68KDEC_NAME_SIZE + 1 + M68KDEC_OPERAND_MAX * (M68KDEC_OPERAND_SIZE + 2) + 1];
	size_t used;
	unsigned index;

	/* Starts the line with the mnemonic. */
	strcpy(line, state->name);

	/* Appends a tab and the operands separated by a comma and a space. */
	for (index = 0;
	     index < state->operand_count;
	     index++) {
		if (index == 0) {
			strcat(line, "\t");
		} else {
			strcat(line, ", ");
		}
		strcat(line, state->operand[index]);
	}

	/* Refuses a text that does not fit the caller's buffer with its end. */
	used = strlen(line);
	if (used + 1 > text_size)
		return -1;

	/* Copies the line with its end. */
	memcpy(text, line, used + 1);

	/* Succeeded: the text is written. */
	return 0;
}
