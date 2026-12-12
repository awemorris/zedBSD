/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A PowerPC decoder written from the programming environments manuals alone,
 * independently of the encoder, for the round-trip tests.  It reads the
 * instructions of the 32-bit architecture and, in the 64-bit mode, the
 * additional instructions of the 64-bit architecture, and writes the canonical
 * text of the assembler syntax.
 *
 * The text is "mnemonic", or "mnemonic", a tab and the operands separated by
 * ", ".  A register is %r3, %f1 or %cr1; an immediate is decimal with a
 * leading "-" when negative; a memory operand is "disp(%rA)" with the
 * displacement always written; a condition register bit and the fields of a
 * trap, a mask or a special-purpose register are plain decimal numbers.  The
 * relative target of a branch is ".+N" or ".-N" counted in bytes from the
 * start of the instruction; the target of an absolute branch is the decimal
 * sign-extended address.  An extended (simplified) mnemonic is written only
 * for the forms listed in the header of ppcdec.c, and every other word is
 * written with its basic mnemonic and every field as a number.  A word that
 * sets a reserved bit is refused.
 *
 * The header does not include any header of the target.
 */

#ifndef ZCC_TESTS_PPCDEC_H
#define ZCC_TESTS_PPCDEC_H

#include <stddef.h>
#include <stdint.h>

/*
 * Decodes one instruction word to its canonical text.
 *
 * mode64 selects the 64-bit architecture: when it is zero an instruction that
 * exists only in the 64-bit architecture is refused.  Returns 0 and a
 * terminated string in text, or -1 (and an empty string) for a word outside
 * the instruction set, one with a reserved bit set, one the mode does not
 * have, or one whose text does not fit in text_size bytes.
 */
int ppcdec_decode(uint32_t word, int mode64, char *text, size_t text_size);

#endif
