/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Chooses the instruction decoder of the zedBSD objdump command from the
 * machine of the file.
 */

#include "userland/base/objdump/dis.h"

/*
 * Returns the decoder of a machine.
 *
 * No machine has a decoder of its own yet, so every file gets the decoder
 * that writes each byte as data.
 */
const struct objdump_disassembler *
objdump_disassembler_for(
	uint16_t machine,
	int is64)
{
	/* The machine and the class would choose among the decoders. */
	(void)machine;
	(void)is64;

	/* Reports the decoder that refuses every byte. */
	return &objdump_disassembler_none;
}
