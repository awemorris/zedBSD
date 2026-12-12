/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The assembly text every target shares: section choice, symbol names and
 * labels, linkage directives, and object data as bytes, zero runs and
 * pointer words with relocations.
 *
 * The output depends only on the module: symbols are written in their
 * numbering order and bytes as they are.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"

ZC_STUB_STATIC static const char *data_section(const struct ir_symbol *symbol);
ZC_STUB_STATIC static void emit_section_switch(const struct ir_module *module, const char *section, unsigned kind, struct zc_buf *out);
ZC_STUB_STATIC static void emit_linkage(const struct ir_module *module, const struct ir_symbol *symbol, const char *name, struct zc_buf *out);
ZC_STUB_STATIC static void emit_bytes(const unsigned char *bytes, uint64_t length, struct zc_buf *out);
ZC_STUB_STATIC static void emit_reloc_word(const struct ir_module *module, const struct ir_data_reloc *reloc, struct zc_buf *out);
ZC_STUB_STATIC static unsigned log2_align(unsigned align);
ZC_STUB_STATIC static const char *type_marker(const struct ir_module *module);

/*
 * Symbol = index + 1.
 */
void
cg_emit_symbol_name(
	const struct ir_module *module,
	uint32_t symbol,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/*
 * ".L<index>.<block>".
 */
void
cg_emit_block_label(
	const struct ir_module *module,
	uint32_t func_symbol,
	uint32_t block,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(func_symbol);
	ZC_UNUSED_PARAMETER(block);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/*
 * ".L<index>.<kind><number>", e.g.
 */
void
cg_emit_local_label(
	const struct ir_module *module,
	uint32_t func_symbol,
	char kind,
	uint32_t number,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(func_symbol);
	ZC_UNUSED_PARAMETER(kind);
	ZC_UNUSED_PARAMETER(number);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/*
 * Writes the section, alignment, linkage, type and label lines that open a function.
 */
void
cg_emit_function_begin(
	const struct ir_module *module,
	uint32_t symbol,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/*
 * Writes the .size line that closes a function.
 */
void
cg_emit_function_end(
	const struct ir_module *module,
	uint32_t symbol,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/*
 * Writes a defined object: section, linkage, alignment, label, bytes, zero runs and pointer words.
 */
void
cg_emit_data(
	const struct ir_module *module,
	uint32_t symbol,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/*
 * Writes the .weak line of an undefined weak symbol.
 */
void
cg_emit_weak_reference(
	const struct ir_module *module,
	uint32_t symbol,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Returns the section an object goes to by its flags and data. */
ZC_STUB_STATIC static const char *
data_section(
	const struct ir_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return NULL;
}

/* Writes a section directive when the section changes. */
ZC_STUB_STATIC static void
emit_section_switch(
	const struct ir_module *module,
	const char *section,
	unsigned kind,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(section);
	ZC_UNUSED_PARAMETER(kind);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Writes the linkage and visibility directives of a symbol. */
ZC_STUB_STATIC static void
emit_linkage(
	const struct ir_module *module,
	const struct ir_symbol *symbol,
	const char *name,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* .byte lines and .zero runs. */
ZC_STUB_STATIC static void
emit_bytes(
	const unsigned char *bytes,
	uint64_t length,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(length);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Writes one pointer word of an object with its symbol and addend. */
ZC_STUB_STATIC static void
emit_reloc_word(
	const struct ir_module *module,
	const struct ir_data_reloc *reloc,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(reloc);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Returns the base-2 logarithm of a power-of-two alignment. */
ZC_STUB_STATIC static unsigned
log2_align(
	unsigned align)
{
	ZC_UNUSED_PARAMETER(align);

	ZC_STUB();
	return 0;
}

/* "@" or "%" (arm64) */
ZC_STUB_STATIC static const char *
type_marker(
	const struct ir_module *module)
{
	ZC_UNUSED_PARAMETER(module);

	ZC_STUB();
	return NULL;
}
