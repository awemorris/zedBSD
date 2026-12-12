/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * An i386 decoder written from the instruction set reference alone,
 * independently of the encoder, for the tests of the 32-bit x86 target: it
 * decodes the instructions the assembler is documented to know, and the
 * short forms of them a compiler does not write, into one canonical AT&T
 * text.
 *
 * The text is the same one the encoder's formatter writes: the mnemonic with
 * its size suffix, a tab, then the operands source first and separated by a
 * comma and a space; a lock prefix is "lock " before the mnemonic; an
 * immediate is $ and a decimal; a memory operand is disp(base,index,scale)
 * with a decimal displacement that is left out when it is zero; a branch
 * target is .+N or .-N from the start of the instruction.
 */

#ifndef ZCC_TESTS_I386DEC_H
#define ZCC_TESTS_I386DEC_H

#include <stddef.h>

/*
 * Decodes the instruction at bytes into its canonical AT&T text: 0 with
 * text and *inst_length set, or -1 for an encoding outside the subset, one
 * that runs past length, or a text longer than text_size.
 */
int i386dec_decode(const unsigned char *bytes, size_t length, char *text, size_t text_size, unsigned *inst_length);

#endif
