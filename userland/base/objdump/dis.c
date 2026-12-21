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

#include "userland/base/common/elf_file.h"
#include "userland/base/objdump/dis.h"

/*
 * Returns the decoder of a machine.
 *
 * A file of x86_64 code gets the x86_64 decoder, a file of arm64 code the
 * arm64 decoder and a file of riscv64 code the riscv64 decoder.  Every other
 * machine gets the decoder that writes each byte as data.
 */
const struct objdump_disassembler *
objdump_disassembler_for(
	uint16_t machine,
	int is64)
{
	/* Chooses the decoder of x86_64 code; the class does not change its instructions (the x32 files use the same ones). */
	if (machine == ELF_FILE_EM_X86_64)
		return &objdump_disassembler_x86_64;

	/* Chooses the decoder of arm64 code; the class does not change its instructions. */
	if (machine == ELF_FILE_EM_AARCH64)
		return &objdump_disassembler_arm64;

	/* Chooses the decoder of riscv64 code (the decoder reads the 64-bit instructions, so a 32-bit file is not given it). */
	if (machine == ELF_FILE_EM_RISCV && is64 != 0)
		return &objdump_disassembler_riscv64;

	/* Reports the decoder that refuses every byte. */
	return &objdump_disassembler_none;
}
