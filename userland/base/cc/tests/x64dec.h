/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * An x86_64 decoder written from the instruction set reference alone,
 * independently of the encoder, for the round-trip tests: it decodes the
 * subset of instructions the encoder knows into the encoder's operand form.
 */

#ifndef ZCC_TESTS_X64DEC_H
#define ZCC_TESTS_X64DEC_H

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "x86_64/x64.h"

/*
 * A decoded instruction in the same normalized form the encoder takes.
 *
 * Immediates and displacements are sign-extended from the width of their
 * field (a shift count and the operand of int are not).  A memory operand
 * without an index has scale 1.  The target of a call or jump is the
 * relative displacement as written in the bytes, and an indirect call or
 * jump has the indirect flag set.  The condition of a jump, a set
 * instruction or a conditional move is spelled with the first name of its
 * pair (e, ne, b, ae, be, a, s, ns, p, np, l, ge, le, g, o, no).
 */
struct x64dec_inst {
	char mnemonic[16];		/* the AT&T spelling with suffix, as in the encoder's table */
	int lock;			/* a lock prefix (0xF0) was written before the instruction */
	unsigned rep;			/* 0, or the 0xF3 of a repeat prefix written before the instruction (rep ret) */
	unsigned operand_count;
	struct x64_asm_operand op[3];	/* AT&T order; expr.value holds displacements and immediates */
	unsigned length;
};

/*
 * Decodes the instruction at bytes: 0, or -1 for an encoding outside the
 * subset or one that runs past length.
 */
int x64dec_decode(const unsigned char *bytes, size_t length, struct x64dec_inst *out);

#endif
