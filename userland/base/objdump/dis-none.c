/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The instruction decoder of the zedBSD objdump command that knows no
 * instruction.  It stands for a machine the command cannot read, so the
 * bytes of its code are written one by one as data.
 */

#include "userland/base/objdump/dis.h"

static int decode_none(const unsigned char *bytes, size_t length, uint64_t address, char *text, size_t text_size, size_t *consumed, struct objdump_reference *reference);

/* The decoder of a machine that has none. */
const struct objdump_disassembler objdump_disassembler_none = {
	"none",
	decode_none
};

/*
 * Refuses the bytes: no byte is an instruction this decoder knows.
 *
 * The text is empty and one byte is consumed, as the caller will move one
 * byte on after it has written the byte as data.
 */
static int
decode_none(
	const unsigned char *bytes,
	size_t length,
	uint64_t address,
	char *text,
	size_t text_size,
	size_t *consumed,
	struct objdump_reference *reference)
{
	/* The decoder reads nothing, so the bytes and the address are unused. */
	(void)bytes;
	(void)length;
	(void)address;

	/* The text is empty and names no address. */
	if (text_size > 0)
		text[0] = '\0';

	if (reference != NULL)
		reference->has_address = 0;

	/* One byte is passed over. */
	*consumed = 1;

	/* Reports that the bytes are not an instruction. */
	return -1;
}
