/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * An arm64 decoder written from the architecture reference alone,
 * independently of the encoder, for the round-trip tests.
 */

#ifndef ZCC_TESTS_A64DEC_H
#define ZCC_TESTS_A64DEC_H

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "arm64/a64.h"

/*
 * A decoded instruction in the encoder's normalized form.
 */
struct a64dec_inst {
	char mnemonic[16];		/* canonical spelling the encoder accepts (aliases resolved to the preferred form) */
	unsigned operand_count;
	struct a64_asm_operand op[5];	/* expr.value holds immediates and PC-relative offsets */
};

/*
 * Decodes one instruction word at address: 0, or -1 for an encoding outside
 * the subset.
 */
int a64dec_decode(uint32_t word, uint64_t address, struct a64dec_inst *out);

#endif
