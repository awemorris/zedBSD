/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * An m68k decoder written from the programmer's reference manual alone,
 * independently of the encoder, for the tests of the m68k target: it decodes
 * the integer and floating-point instructions the assembler is documented to
 * know, and the forms of them a compiler does not write, into one canonical
 * text.
 *
 * The text is the mnemonic with its size suffix (a branch always carries
 * .s, .w or .l), a tab, then the operands source first and separated by a
 * comma and a space; a register is written with a percent sign (a7 is
 * %sp), an immediate is # and a decimal, a memory operand is (%a0),
 * (%a0)+, -(%a0), 8(%a0), (8,%a0,%d1.l*4), 8(%pc), N:w for an absolute word
 * address and N for an absolute long address; a branch target is .+N or .-N
 * from the start of the instruction.  Instructions that name a list of
 * registers write it as %d0-%d3/%a2.
 *
 * The header does not include any header of the target.
 */

#ifndef ZCC_TESTS_M68KDEC_H
#define ZCC_TESTS_M68KDEC_H

#include <stddef.h>

/*
 * Decodes the instruction at bytes into its canonical text: 0 with text and
 * *inst_length set (the bytes the instruction takes, always even), or -1 for
 * an encoding outside the subset, one that runs past length, or a text
 * longer than text_size.
 */
int m68kdec_decode(const unsigned char *bytes, size_t length, char *text, size_t text_size, unsigned *inst_length);

#endif
