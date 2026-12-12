/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The toy assembler target of the assembler core's tests (see as_toy.h for
 * its instructions, relocation numbers and directives).
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "as/as.h"
#include "tests/unit/as_toy.h"

ZC_STUB_STATIC static int toy_instruction(struct as_ctx *ctx, const char *mnemonic, struct as_lexer *lex);
ZC_STUB_STATIC static int toy_apply_fixup(struct as_ctx *ctx, const struct as_fixup *fixup, unsigned char *place, int64_t value);
ZC_STUB_STATIC static unsigned toy_modifier(const char *name);
ZC_STUB_STATIC static int toy_directive(struct as_ctx *ctx, const char *name, struct as_lexer *lex);
ZC_STUB_STATIC static uint32_t toy_data_reloc(unsigned size, int pc_relative, unsigned modifier);
ZC_STUB_STATIC static int toy_fill_code(unsigned char *out, size_t size);

/* The toy target's operations; it borrows the x86_64 description for the object's machine. */
const struct as_target_ops as_toy_ops = {
	&zc_target_x86_64,
	"#",
	toy_instruction,
	toy_apply_fixup,
	toy_modifier,
	toy_directive,
	toy_data_reloc,
	toy_fill_code
};

/* Encodes one toy instruction and its fixup. */
ZC_STUB_STATIC static int
toy_instruction(
	struct as_ctx *ctx,
	const char *mnemonic,
	struct as_lexer *lex)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(mnemonic);
	ZC_UNUSED_PARAMETER(lex);

	ZC_STUB();
	return 0;
}

/* Writes types 100 to 103 and 110 to 115 with range checks; keeps 104 as a relocation. */
ZC_STUB_STATIC static int
toy_apply_fixup(
	struct as_ctx *ctx,
	const struct as_fixup *fixup,
	unsigned char *place,
	int64_t value)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(fixup);
	ZC_UNUSED_PARAMETER(place);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Knows no modifier. */
ZC_STUB_STATIC static unsigned
toy_modifier(
	const char *name)
{
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}

/* Handles .toyflag and .toystate. */
ZC_STUB_STATIC static int
toy_directive(
	struct as_ctx *ctx,
	const char *name,
	struct as_lexer *lex)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(lex);

	ZC_STUB();
	return 0;
}

/* Returns 110 to 115. */
ZC_STUB_STATIC static uint32_t
toy_data_reloc(
	unsigned size,
	int pc_relative,
	unsigned modifier)
{
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(pc_relative);
	ZC_UNUSED_PARAMETER(modifier);

	ZC_STUB();
	return 0;
}

/* Fills code padding with 0xCC. */
ZC_STUB_STATIC static int
toy_fill_code(
	unsigned char *out,
	size_t size)
{
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return 0;
}
