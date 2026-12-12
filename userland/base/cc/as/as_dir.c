/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The core directives: sections (with the default flags and types of the
 * usual names), symbol binding, visibility, type and size, alignment and
 * padding, data of every size, strings, space, common symbols, .set, .file,
 * and the directives accepted and ignored.  A target's own directives go
 * to its directive callback first.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"

/*
 * One core directive and its handler, a row of the constant table of
 * directives.
 */
struct as_directive_entry {
	const char *name;
	int (*handler)(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
	unsigned argument;		/* size for data directives, kind for alignment, etc. */
};

/*
 * The default flags and type of a section named without them, by exact
 * name or "name." prefix: a row of the constant table of defaults.
 */
struct as_section_default {
	const char *name;
	int is_prefix;			/* matches name and name followed by '.' */
	uint32_t type;
	uint64_t flags;
};

/* The core directives; only the terminating row until the table is filled. */
ZC_STUB_STATIC static const struct as_directive_entry as_directives[] = {
	{ NULL, NULL, 0 }
};

/* The section defaults, exact names before prefixes; only the terminating row until filled. */
ZC_STUB_STATIC static const struct as_section_default as_section_defaults[] = {
	{ NULL, 0, 0, 0 }
};

ZC_STUB_STATIC static int as_dir_section_switch(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
ZC_STUB_STATIC static int as_dir_section(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
ZC_STUB_STATIC static int as_dir_popsection(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
ZC_STUB_STATIC static int as_dir_previous(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
ZC_STUB_STATIC static int as_dir_binding(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
ZC_STUB_STATIC static int as_dir_visibility(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
ZC_STUB_STATIC static int as_dir_type(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
ZC_STUB_STATIC static int as_dir_size(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
ZC_STUB_STATIC static int as_dir_align(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
ZC_STUB_STATIC static int as_dir_data(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
ZC_STUB_STATIC static int as_dir_space(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
ZC_STUB_STATIC static int as_dir_string(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
ZC_STUB_STATIC static int as_dir_comm(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
ZC_STUB_STATIC static int as_dir_set(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
ZC_STUB_STATIC static int as_dir_file(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
ZC_STUB_STATIC static int as_dir_ignore(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
ZC_STUB_STATIC static int as_parse_section_flags(struct as_ctx *ctx, const char *text, size_t length, uint64_t *flags);
ZC_STUB_STATIC static int as_parse_section_type(struct as_ctx *ctx, struct as_lexer *lex, uint32_t *type);
ZC_STUB_STATIC static uint32_t as_section_get(struct as_ctx *ctx, const char *name, uint32_t type, uint64_t flags, uint64_t entry_size, int explicit_flags);
ZC_STUB_STATIC static int as_read_symbol_list(struct as_ctx *ctx, struct as_lexer *lex, uint32_t *symbols, size_t capacity, size_t *count);
ZC_STUB_STATIC static int as_pad(struct as_ctx *ctx, uint64_t alignment, int has_fill, uint64_t fill, uint64_t max_skip);
ZC_STUB_STATIC static void as_emit_data_value(struct as_ctx *ctx, const struct as_expr *expr, unsigned size);

/*
 * Carries out one core directive (name without the leading '.').
 */
int
as_directive(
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

/* .text .data .bss .rodata. */
ZC_STUB_STATIC static int
as_dir_section_switch(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* .section .pushsection. */
ZC_STUB_STATIC static int
as_dir_section(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* .popsection. */
ZC_STUB_STATIC static int
as_dir_popsection(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* Carries out .previous. */
ZC_STUB_STATIC static int
as_dir_previous(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* .globl .global .local .weak. */
ZC_STUB_STATIC static int
as_dir_binding(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* .hidden .protected .internal. */
ZC_STUB_STATIC static int
as_dir_visibility(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* Carries out .type. */
ZC_STUB_STATIC static int
as_dir_type(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* Carries out .size. */
ZC_STUB_STATIC static int
as_dir_size(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* .align .p2align .balign. */
ZC_STUB_STATIC static int
as_dir_align(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* .byte .short ... .quad. */
ZC_STUB_STATIC static int
as_dir_data(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* .zero .skip .space. */
ZC_STUB_STATIC static int
as_dir_space(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* .ascii .asciz .string. */
ZC_STUB_STATIC static int
as_dir_string(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* .comm .lcomm. */
ZC_STUB_STATIC static int
as_dir_comm(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* .set .equ. */
ZC_STUB_STATIC static int
as_dir_set(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* Carries out .file. */
ZC_STUB_STATIC static int
as_dir_file(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* .ident .loc .cfi_*. */
ZC_STUB_STATIC static int
as_dir_ignore(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* Reads the flags string of .section. */
ZC_STUB_STATIC static int
as_parse_section_flags(
	struct as_ctx *ctx,
	const char *text,
	size_t length,
	uint64_t *flags)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(length);
	ZC_UNUSED_PARAMETER(flags);

	ZC_STUB();
	return 0;
}

/* Reads the @type of .section. */
ZC_STUB_STATIC static int
as_parse_section_type(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	uint32_t *type)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Returns the object section of a name, creating it with its defaults or the given flags. */
ZC_STUB_STATIC static uint32_t
as_section_get(
	struct as_ctx *ctx,
	const char *name,
	uint32_t type,
	uint64_t flags,
	uint64_t entry_size,
	int explicit_flags)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(flags);
	ZC_UNUSED_PARAMETER(entry_size);
	ZC_UNUSED_PARAMETER(explicit_flags);

	ZC_STUB();
	return 0;
}

/* Reads a comma-separated list of symbol names. */
ZC_STUB_STATIC static int
as_read_symbol_list(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	uint32_t *symbols,
	size_t capacity,
	size_t *count)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(symbols);
	ZC_UNUSED_PARAMETER(capacity);
	ZC_UNUSED_PARAMETER(count);

	ZC_STUB();
	return 0;
}

/* Pads the current section to an alignment with a fill value or no-ops. */
ZC_STUB_STATIC static int
as_pad(
	struct as_ctx *ctx,
	uint64_t alignment,
	int has_fill,
	uint64_t fill,
	uint64_t max_skip)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(alignment);
	ZC_UNUSED_PARAMETER(has_fill);
	ZC_UNUSED_PARAMETER(fill);
	ZC_UNUSED_PARAMETER(max_skip);

	ZC_STUB();
	return 0;
}

/* Emits one data value of size bytes, with a fixup when it is not constant. */
ZC_STUB_STATIC static void
as_emit_data_value(
	struct as_ctx *ctx,
	const struct as_expr *expr,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
}
