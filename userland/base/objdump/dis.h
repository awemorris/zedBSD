/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the instruction decoders of the zedBSD objdump command.
 *
 * Each machine has one decoder, a table of one name and one function.  The
 * command asks for the decoder of the machine of a file and turns the bytes
 * of an executable section into text with it.
 */

#ifndef USERLAND_BASE_OBJDUMP_DIS_H
#define USERLAND_BASE_OBJDUMP_DIS_H

#include <stddef.h>
#include <stdint.h>

/*
 * The address an instruction names in its text: the target of a branch or a
 * call, or the place a PC-relative operand points to.  The caller may follow
 * it with the name of the symbol at that address.
 */
struct objdump_reference {
	int has_address;	/* 0 when the instruction names no address */
	uint64_t address;
};

/*
 * One instruction decoder.  decode reads at most length bytes at bytes
 * (the instruction's address is address), writes the text without a
 * newline into text (always NUL-terminated, truncated to text_size), and
 * sets *consumed to the bytes the instruction takes (at least 1).  When
 * reference is not NULL, it is set to the address the text names, written
 * last in the text, or has_address is 0.  It returns 0, or -1 when the
 * bytes are not an instruction it knows; then the caller prints one
 * ".byte 0x.." and moves 1 byte on.
 */
struct objdump_disassembler {
	const char *name;	/* "x86_64", "arm64", "riscv64", "none" */
	int (*decode)(const unsigned char *bytes, size_t length, uint64_t address, char *text, size_t text_size, size_t *consumed, struct objdump_reference *reference);
};

/*
 * Returns the decoder of a machine, the value of e_machine, for a file of
 * the class that is64 says (1 for ELFCLASS64).
 *
 * It never returns NULL: a machine without a decoder gets
 * objdump_disassembler_none.
 */
const struct objdump_disassembler *objdump_disassembler_for(uint16_t machine, int is64);

/*
 * The decoder that knows no instruction: every byte is refused, so the
 * caller writes each byte as data.
 */
extern const struct objdump_disassembler objdump_disassembler_none;

/*
 * The decoder of x86_64 code: the general integer instructions, with the
 * AT&T spelling the zedBSD assembler reads.
 */
extern const struct objdump_disassembler objdump_disassembler_x86_64;

/*
 * The decoder of arm64 code: the integer, load and store, branch and system
 * instructions and the scalar floating-point instructions of A64.  The
 * instruction is always four bytes: a word it does not know is written as
 * ".word", and only an instruction cut off by the end of the bytes is refused.
 */
extern const struct objdump_disassembler objdump_disassembler_arm64;

/*
 * The decoder of riscv64 code: the RV64GC instructions (the compressed ones
 * written under the name of the instruction they stand for) and the privileged
 * instructions sret, mret, wfi and sfence.vma.  An instruction is 2 or 4
 * bytes: a word it does not know is written as ".word" and a parcel it does
 * not know as ".short", and only an instruction cut off by the end of the
 * bytes is refused.
 */
extern const struct objdump_disassembler objdump_disassembler_riscv64;

#endif
