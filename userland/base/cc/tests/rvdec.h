/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A riscv64 decoder written from the ISA manual alone, independently of
 * the encoder, for the round-trip tests (real instructions only).
 */

#ifndef ZCC_TESTS_RVDEC_H
#define ZCC_TESTS_RVDEC_H

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "riscv64/rv.h"

/*
 * A decoded instruction in the same normalized form the encoder takes.
 */
struct rvdec_inst {
	char mnemonic[16];		/* "addi", "amoadd.d.aqrl", "fcvt.l.d" */
	unsigned operand_count;
	struct rv_asm_operand op[4];	/* written order; expr.value holds immediates and branch offsets */
};

/*
 * Decodes one instruction word: 0, or -1 for an encoding outside the subset
 * (compressed instructions included).
 */
int rvdec_decode(uint32_t word, struct rvdec_inst *out);

/*
 * Expands and decodes one 16-bit RV64C instruction halfword into its
 * equivalent 32-bit word and normalized instruction: 0, or -1 for reserved,
 * HINT, or non-compressed encodings.
 */
int rvdec_decode16(uint16_t half, uint32_t *word, struct rvdec_inst *out);

#endif
