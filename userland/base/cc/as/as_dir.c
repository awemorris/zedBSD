/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The core directives: sections (with the default flags and types of the
 * usual names), symbol binding, visibility, type and size, alignment and
 * padding, data of every size, floating-point data, strings, space, common symbols, .set, .file,
 * and the directives accepted and ignored.  A target's own directives go
 * to its directive callback first.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/types.h>
#include <sys/stat.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_num.h"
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

/* The most symbols one .globl, .weak, .hidden or similar directive may name. */
#define AS_SYMBOL_LIST_MAX 64

/* The kind of diagnostic .error and .warning raise (the entry's argument). */
#define AS_MESSAGE_ERROR 0
#define AS_MESSAGE_WARNING 1

/* The largest alignment a directive may ask for: 2^24 bytes. */
#define AS_ALIGN_MAX_LOG2 24U

/* The max-skip value of an alignment that has no maximum. */
#define AS_NO_MAX_SKIP (~(uint64_t)0)

/* The most bytes .zero, .skip, .space, .org and .fill may reserve in a section with contents. */
#define AS_SPACE_MAX 0x40000000UL

/* The largest size of one unit of .fill. */
#define AS_FILL_UNIT_MAX 8U

/* Values of as_directive_entry.argument for .section and .pushsection. */
#define AS_SECTION_PLAIN	0U
#define AS_SECTION_PUSH		1U

/* Values of as_directive_entry.argument for .globl, .local and .weak. */
#define AS_BINDING_GLOBAL	0U
#define AS_BINDING_LOCAL	1U
#define AS_BINDING_WEAK		2U

/* Values of as_directive_entry.argument for .align, .p2align and .balign. */
#define AS_ALIGN_NATIVE		0U
#define AS_ALIGN_POWER		1U
#define AS_ALIGN_BYTES		2U

/* Values of as_directive_entry.argument for .ascii, .asciz and .string. */
#define AS_STRING_PLAIN		0U
#define AS_STRING_TERMINATED	1U

/* Values of as_directive_entry.argument for .comm and .lcomm. */
#define AS_COMM_COMMON		0U
#define AS_COMM_LOCAL		1U

/* The argument of .word, whose size depends on the target. */
#define AS_DATA_WORD		0U

/* The largest file .incbin or .include takes in: 64 MiB. */
#define AS_INCBIN_MAX		0x4000000UL

/* The deepest nesting of .include directives. */
#define AS_INCLUDE_DEPTH_MAX	64U

static int as_dir_section_switch(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_section(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_popsection(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_previous(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_binding(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_visibility(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_type(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_size(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_align(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_data(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_float(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_space(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_org(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_fill(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_string(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_include(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_incbin(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_comm(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_set(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_file(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_ignore(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_err(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_message(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_print(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);
static int as_dir_ltorg(struct as_ctx *ctx, struct as_lexer *lex, const struct as_directive_entry *entry);

/*
 * The core directives, by name without the leading '.'.
 *
 * as_directive searches it from the top; a name that begins with "cfi_" is
 * ignored without a row.  It is constant and lives as long as the program.
 */
static const struct as_directive_entry as_directives[] = {
	{ "text", as_dir_section_switch, 0 },
	{ "data", as_dir_section_switch, 0 },
	{ "bss", as_dir_section_switch, 0 },
	{ "rodata", as_dir_section_switch, 0 },
	{ "section", as_dir_section, AS_SECTION_PLAIN },
	{ "pushsection", as_dir_section, AS_SECTION_PUSH },
	{ "popsection", as_dir_popsection, 0 },
	{ "previous", as_dir_previous, 0 },
	{ "globl", as_dir_binding, AS_BINDING_GLOBAL },
	{ "global", as_dir_binding, AS_BINDING_GLOBAL },
	{ "local", as_dir_binding, AS_BINDING_LOCAL },
	{ "weak", as_dir_binding, AS_BINDING_WEAK },
	{ "hidden", as_dir_visibility, ZC_STV_HIDDEN },
	{ "protected", as_dir_visibility, ZC_STV_PROTECTED },
	{ "internal", as_dir_visibility, ZC_STV_INTERNAL },
	{ "type", as_dir_type, 0 },
	{ "size", as_dir_size, 0 },
	{ "align", as_dir_align, AS_ALIGN_NATIVE },
	{ "p2align", as_dir_align, AS_ALIGN_POWER },
	{ "balign", as_dir_align, AS_ALIGN_BYTES },
	{ "byte", as_dir_data, 1 },
	{ "short", as_dir_data, 2 },
	{ "2byte", as_dir_data, 2 },
	{ "hword", as_dir_data, 2 },
	{ "long", as_dir_data, 4 },
	{ "4byte", as_dir_data, 4 },
	{ "int", as_dir_data, 4 },
	{ "quad", as_dir_data, 8 },
	{ "8byte", as_dir_data, 8 },
	{ "word", as_dir_data, AS_DATA_WORD },
	{ "float", as_dir_float, 4 },
	{ "single", as_dir_float, 4 },
	{ "double", as_dir_float, 8 },
	{ "zero", as_dir_space, 0 },
	{ "skip", as_dir_space, 0 },
	{ "space", as_dir_space, 0 },
	{ "org", as_dir_org, 0 },
	{ "fill", as_dir_fill, 0 },
	{ "ascii", as_dir_string, AS_STRING_PLAIN },
	{ "asciz", as_dir_string, AS_STRING_TERMINATED },
	{ "string", as_dir_string, AS_STRING_TERMINATED },
	{ "include", as_dir_include, 0 },
	{ "incbin", as_dir_incbin, 0 },
	{ "comm", as_dir_comm, AS_COMM_COMMON },
	{ "lcomm", as_dir_comm, AS_COMM_LOCAL },
	{ "set", as_dir_set, 0 },
	{ "equ", as_dir_set, 0 },
	{ "file", as_dir_file, 0 },
	{ "ltorg", as_dir_ltorg, 0 },
	{ "pool", as_dir_ltorg, 0 },
	{ "ident", as_dir_ignore, 0 },
	{ "loc", as_dir_ignore, 0 },
	{ "addrsig", as_dir_ignore, 0 },
	{ "addrsig_sym", as_dir_ignore, 0 },
	{ "err", as_dir_err, 0 },
	{ "error", as_dir_message, AS_MESSAGE_ERROR },
	{ "warning", as_dir_message, AS_MESSAGE_WARNING },
	{ "print", as_dir_print, 0 },
	{ NULL, NULL, 0 }
};

/*
 * The flags and type a section gets when .section names it without them.
 *
 * Exact names come before prefixes, because as_section_get tries every exact
 * row first and the prefix rows after.  The rows are constant.
 * Values referenced: the special sections table of the ELF specification
 * (names, types and flags); the prefix rows are this assembler's choice.
 */
static const struct as_section_default as_section_defaults[] = {
	{ ".note.GNU-stack", 0, ZC_SHT_PROGBITS, 0 },
	{ ".comment", 0, ZC_SHT_PROGBITS, ZC_SHF_MERGE | ZC_SHF_STRINGS },
	{ ".text", 1, ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR },
	{ ".data", 1, ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE },
	{ ".bss", 1, ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE },
	{ ".rodata", 1, ZC_SHT_PROGBITS, ZC_SHF_ALLOC },
	{ ".tdata", 1, ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS },
	{ ".tbss", 1, ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS },
	{ ".init_array", 1, ZC_SHT_INIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE },
	{ ".fini_array", 1, ZC_SHT_FINI_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE },
	{ ".preinit_array", 1, ZC_SHT_PREINIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE },
	{ ".note", 1, ZC_SHT_NOTE, ZC_SHF_ALLOC },
	{ NULL, 0, 0, 0 }
};

static int as_read_constant(struct as_ctx *ctx, struct as_lexer *lex, int64_t *value);
static const struct as_section_default *as_section_default_for(const char *name);
static void as_switch_section(struct as_ctx *ctx, uint32_t section);
static int as_read_section_name(struct as_ctx *ctx, struct as_lexer *lex, char **name);
static int as_read_at_name(struct as_ctx *ctx, struct as_lexer *lex, const char *const *names, size_t count, size_t *chosen);
static int as_parse_section_flags(struct as_ctx *ctx, const char *text, size_t length, uint64_t *flags);
static int as_parse_section_type(struct as_ctx *ctx, struct as_lexer *lex, uint32_t *type);
static uint32_t as_section_get(struct as_ctx *ctx, const char *name, uint32_t group_index, uint32_t type, uint64_t flags, uint64_t entry_size, int explicit_flags);
static uint32_t as_group_get(struct as_ctx *ctx, const char *group_name, int comdat);
static int as_read_group(struct as_ctx *ctx, struct as_lexer *lex, char **group_name, int *comdat);
static int as_read_symbol_list(struct as_ctx *ctx, struct as_lexer *lex, uint32_t *symbols, size_t capacity, size_t *count);
static int as_read_symbol_name(struct as_ctx *ctx, struct as_lexer *lex, uint32_t *symbol);
static int as_pad(struct as_ctx *ctx, uint64_t alignment, int has_fill, uint64_t fill, uint64_t max_skip);
static int as_literal_shareable(const struct as_expr *expr);
static int as_literal_same_expr(const struct as_expr *first, const struct as_expr *second);
static void as_emit_data_value(struct as_ctx *ctx, const struct as_expr *expr, unsigned size);
static void as_emit_zeros(struct as_ctx *ctx, uint64_t count, unsigned char fill);
static int as_read_float(struct as_ctx *ctx, const char *text, size_t length, enum zc_fp_format format, struct zc_fp *value);
static int as_float_word(const char *text, size_t length, const char *word);
static FILE *as_incbin_open(const struct as_ctx *ctx, const char *path, struct zc_buf *opened_path);
static FILE *as_incbin_try(const char *path);
static int as_incbin_emit(struct as_ctx *ctx, const char *path, int64_t skip, int has_count, int64_t count);

/*
 * Carries out one core directive (name without the leading '.').
 */
int
as_directive(
	struct as_ctx *ctx,
	const char *name,
	struct as_lexer *lex)
{
	const struct as_directive_entry *entry;
	int different;
	int status;

	/* Directives of the DWARF call frame family are accepted and dropped as a group. */
	different = strncmp(name, "cfi_", 4);
	if (different == 0) {
		status = as_dir_ignore(ctx, lex, NULL);
		if (status != 0)
			return -1;
		return 1;
	}

	/* Looks for the name in the table of core directives. */
	for (entry = as_directives;
	     entry->name != NULL;
	     entry++) {
		different = strcmp(entry->name, name);
		if (different != 0)
			continue;

		/* Runs the directive's handler. */
		status = entry->handler(ctx, lex, entry);
		if (status != 0)
			return -1;
		return 1;
	}

	/* An unknown directive is skipped to the end of its statement, once reported. */
	zc_error(ctx->diag, &ctx->loc, "unknown directive '.%s'", name);
	lex->position = lex->length;
	lex->has_peeked = 0;
	return -1;
}

/*
 * Asks for a word of a literal pool of the current section.
 *
 * The word is size bytes holding the value of expr, and the returned symbol
 * names it once the pool is written.  A word still waiting in this section
 * with the same size and the same value is shared when the value is a number
 * or a plain symbol, so that such a value loaded twice between two pools is
 * stored once; any other expression gets a word of its own.
 */
uint32_t
as_literal_add(
	struct as_ctx *ctx,
	const struct as_expr *expr,
	unsigned size)
{
	struct as_literal *literal;
	char name[48];
	size_t index;
	int same;
	int shareable;

	/* Shares the word of an earlier request that is still waiting. */
	shareable = as_literal_shareable(expr);
	for (index = 0;
	     index < ctx->literals.count && shareable;
	     index++) {
		literal = zc_vec_at(&ctx->literals, index);
		if (literal->emitted)
			continue;
		if (literal->section != ctx->current || literal->size != size)
			continue;
		same = as_literal_same_expr(&literal->expr, expr);
		if (same)
			return literal->symbol;
	}

	/* Names the label of the new word after its place in the list; the name starts with ".L", so it never reaches the symbol table. */
	sprintf(name, ".L.literal%lu", (unsigned long)ctx->literals.count);

	/* Records the word, to be written when the pool of the section is. */
	literal = zc_vec_push(&ctx->literals);
	literal->section = ctx->current;
	literal->size = size;
	literal->expr = *expr;
	literal->symbol = as_symbol_lookup(ctx, name, strlen(name));
	literal->loc = ctx->loc;
	literal->emitted = 0;

	/* The label that names the word. */
	return literal->symbol;
}

/*
 * Writes the words asked for in the current section at its end so far.
 *
 * Each word is aligned to its own size, labelled, and holds its value the
 * way a data directive would write it: bytes for a constant, a relocation
 * for a symbol.  A message about a word names the instruction that asked
 * for it.
 */
void
as_literal_flush(
	struct as_ctx *ctx)
{
	struct as_literal *literal;
	struct zc_loc saved;
	size_t index;
	int status;

	/* Takes the words of this section in the order they were asked for. */
	saved = ctx->loc;
	for (index = 0;
	     index < ctx->literals.count;
	     index++) {
		literal = zc_vec_at(&ctx->literals, index);
		if (literal->emitted || literal->section != ctx->current)
			continue;

		/* Marks the word written first, so that a message cannot write it twice. */
		literal->emitted = 1;
		ctx->loc = literal->loc;

		/* Aligns the word to its size with zeros, because the padding of a pool is data, then labels it and writes its value. */
		status = as_pad(ctx, literal->size, 1, 0, AS_NO_MAX_SKIP);
		if (status != 0)
			continue;
		status = as_symbol_define_here(ctx, literal->symbol);
		if (status != 0)
			continue;
		as_emit_data_value(ctx, &literal->expr, literal->size);
	}

	/* Goes back to the statement that asked for the pool. */
	ctx->loc = saved;
}

/*
 * Writes every word still waiting at the end of its section, the sections in
 * the order their first words were asked for.
 */
void
as_literal_flush_all(
	struct as_ctx *ctx)
{
	struct as_literal *literal;
	uint32_t current;
	size_t index;

	/* Takes the first word that is still waiting, writes the whole pool of its section, and goes on to the next section with a word waiting. */
	current = ctx->current;
	for (index = 0;
	     index < ctx->literals.count;
	     index++) {
		literal = zc_vec_at(&ctx->literals, index);
		if (literal->emitted)
			continue;
		ctx->current = literal->section;
		as_literal_flush(ctx);
	}

	/* Leaves the current section as the source left it. */
	ctx->current = current;
}

/* Reads an expression that must be a constant: 0, or -1 after a diagnostic. */
static int
as_read_constant(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	int64_t *value)
{
	struct as_expr expr;
	int status;

	/* Reads the expression. */
	status = as_parse_expr(ctx, lex, &expr);
	if (status != 0)
		return -1;

	/* A value that needs a symbol is not known while the directive is read. */
	if (!expr.is_constant) {
		zc_error(ctx->diag, &ctx->loc, "expression must be a constant here");
		return -1;
	}

	/* A size that a varying distance gives makes the item that takes it vary too. */
	if (expr.layout_varies)
		as_note_varying(ctx);

	/* Succeeded: the constant. */
	*value = expr.value;
	return 0;
}

/* Finds the row of the section defaults for a name: exact names first, then prefixes; NULL when none. */
static const struct as_section_default *
as_section_default_for(
	const char *name)
{
	const struct as_section_default *row;
	size_t length;
	int different;

	/* Tries the exact names first, in the order of the table. */
	for (row = as_section_defaults;
	     row->name != NULL;
	     row++) {
		if (row->is_prefix)
			continue;
		different = strcmp(row->name, name);
		if (different == 0)
			return row;
	}

	/* Then the prefix rows: the name itself, or the name and a '.' before more. */
	for (row = as_section_defaults;
	     row->name != NULL;
	     row++) {
		if (!row->is_prefix)
			continue;
		length = strlen(row->name);
		different = strncmp(row->name, name, length);
		if (different != 0)
			continue;
		if (name[length] == '\0' || name[length] == '.')
			return row;
	}

	/* No default is known for the name. */
	return NULL;
}

/* Makes a section current and the one before it the previous one. */
static void
as_switch_section(
	struct as_ctx *ctx,
	uint32_t section)
{
	/* Staying in the same section changes nothing. */
	if (section == ctx->current)
		return;

	/* Remembers where we came from, for .previous. */
	ctx->previous = ctx->current;
	ctx->current = section;
}

/* .text .data .bss .rodata. */
static int
as_dir_section_switch(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	char name[16];
	uint32_t section;
	int at_end;

	/* A subsection number cannot be honored: each section is one run of bytes. */
	at_end = as_lex_at_end(lex);
	if (!at_end) {
		zc_error(ctx->diag, &ctx->loc, "subsections are not supported");
		return -1;
	}

	/* Finds or makes the section named after the directive, with its usual flags. */
	sprintf(name, ".%s", entry->name);
	section = as_section_get(ctx, name, ZC_OBJ_NONE, 0, 0, 0, 0);
	if (section == ZC_OBJ_NONE)
		return -1;

	/* Makes it the current section. */
	as_switch_section(ctx, section);

	/* Succeeded: the section is current. */
	return 0;
}

/* Reads the name of the section of a .section directive, raw or quoted: 0, or -1 after a diagnostic. */
static int
as_read_section_name(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	char **name)
{
	struct as_token token;
	size_t start;
	size_t end;
	int status;
	int c;

	/* Skips the blanks before the name. */
	while (lex->position < lex->length) {
		c = (unsigned char)lex->text[lex->position];
		if (c != ' ' && c != '\t')
			break;
		lex->position++;
	}

	/* A quoted name is an ordinary string token. */
	if (lex->position < lex->length && lex->text[lex->position] == '"') {
		status = as_lex_next(lex, &token);
		if (status != 0)
			return -1;
		*name = zc_xstrndup(token.string, token.string_length);
		return 0;
	}

	/* An unquoted name runs to the next comma or blank; it may hold a '-', as .note.GNU-stack does. */
	start = lex->position;
	end = start;
	while (end < lex->length) {
		c = (unsigned char)lex->text[end];
		if (c == ',' || c == ' ' || c == '\t')
			break;
		end++;
	}

	/* A section needs a name. */
	if (end == start) {
		zc_error(ctx->diag, &ctx->loc, "expected a section name");
		return -1;
	}

	/* Takes the name and moves the cursor past it. */
	*name = zc_xstrndup(lex->text + start, end - start);
	lex->position = end;
	lex->has_peeked = 0;

	/* Succeeded: the name, which the caller frees. */
	return 0;
}

/* .section .pushsection. */
static int
as_dir_section(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	struct as_token token;
	char *name;
	uint64_t flags;
	uint64_t entry_size;
	int64_t size_value;
	uint32_t type;
	uint32_t section;
	char *group_name;
	uint32_t group_index;
	int comdat;
	int explicit_flags;
	int accepted;
	int status;

	/* Reads the section's name. */
	status = as_read_section_name(ctx, lex, &name);
	if (status != 0)
		return -1;

	/* The flags, the type and the entry size are optional, in that order. */
	explicit_flags = 0;
	flags = 0;
	type = ZC_SHT_PROGBITS;
	entry_size = 0;
	group_name = NULL;
	comdat = 0;
	accepted = as_lex_accept(lex, ',');
	if (accepted) {
		/* The flags are a string of letters. */
		status = as_lex_next(lex, &token);
		if (status != 0 || token.kind != AS_TOK_STRING) {
			if (status == 0)
				zc_error(ctx->diag, &ctx->loc, "expected a quoted flags string");
			free(name);
			return -1;
		}
		status = as_parse_section_flags(ctx, token.string, token.string_length, &flags);
		if (status != 0) {
			free(name);
			return -1;
		}
		explicit_flags = 1;

		/* The type follows, as "@progbits" or "%progbits". */
		accepted = as_lex_accept(lex, ',');
		if (accepted) {
			status = as_parse_section_type(ctx, lex, &type);
			if (status != 0) {
				free(name);
				return -1;
			}
		}

		/* The entry size follows for a section of fixed-size entries; with the 'G' flag it is only there for a merging section, since the group's name takes the place. */
		if ((flags & ZC_SHF_GROUP) == 0 || (flags & ZC_SHF_MERGE) != 0)
			accepted = as_lex_accept(lex, ',');
		else
			accepted = 0;
		if (accepted) {
			status = as_read_constant(ctx, lex, &size_value);
			if (status != 0 || size_value < 0) {
				if (status == 0)
					zc_error(ctx->diag, &ctx->loc, "entry size is negative");
				free(name);
				return -1;
			}
			entry_size = (uint64_t)size_value;
		}

		/* Merging needs the size of the entries to merge. */
		if ((flags & ZC_SHF_MERGE) != 0 && entry_size == 0) {
			zc_error(ctx->diag, &ctx->loc, "the 'M' flag needs an entry size");
			free(name);
			return -1;
		}

		/* The 'G' flag is followed by the name of the group and, for a COMDAT group, the word comdat. */
		if ((flags & ZC_SHF_GROUP) != 0) {
			status = as_read_group(ctx, lex, &group_name, &comdat);
			if (status != 0) {
				free(name);
				return -1;
			}
		}
	}

	/* Finds or makes the group, when the section has one. */
	group_index = ZC_OBJ_NONE;
	if (group_name != NULL)
		group_index = as_group_get(ctx, group_name, comdat);
	free(group_name);

	/* Finds or makes the section. */
	section = as_section_get(ctx, name, group_index, type, flags, entry_size, explicit_flags);
	free(name);
	if (section == ZC_OBJ_NONE)
		return -1;

	/* .pushsection keeps the section left on the stack. */
	if (entry->argument == AS_SECTION_PUSH) {
		if (ctx->section_depth >= AS_SECTION_STACK_MAX) {
			zc_error(ctx->diag, &ctx->loc, ".pushsection nests too deeply");
			return -1;
		}
		ctx->section_stack[ctx->section_depth] = ctx->current;
		ctx->section_depth++;
	}

	/* Makes the section current. */
	as_switch_section(ctx, section);

	/* Succeeded: the section is current. */
	return 0;
}

/* .popsection. */
static int
as_dir_popsection(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	/* There must be a section to return to. */
	if (ctx->section_depth == 0) {
		zc_error(ctx->diag, &ctx->loc, ".popsection without a matching .pushsection");
		return -1;
	}

	/* Goes back to the section the last .pushsection left. */
	ctx->section_depth--;
	ctx->previous = ctx->current;
	ctx->current = ctx->section_stack[ctx->section_depth];

	/* Succeeded: the pushed section is current again. */
	return 0;
}

/* Carries out .previous. */
static int
as_dir_previous(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	uint32_t swap;

	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	/* Swaps the current section with the one before it. */
	swap = ctx->current;
	ctx->current = ctx->previous;
	ctx->previous = swap;

	/* Succeeded: the previous section is current. */
	return 0;
}

/* Reads one symbol name of a list. */
static int
as_read_symbol_name(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	uint32_t *symbol)
{
	struct as_token token;
	int status;

	/* A symbol is a plain name. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_NAME) {
		zc_error(ctx->diag, &ctx->loc, "expected a symbol name");
		return -1;
	}

	/* Finds or makes the symbol. */
	*symbol = as_symbol_lookup(ctx, token.text, token.length);

	/* Succeeded: the id of the symbol. */
	return 0;
}

/* Reads a comma-separated list of symbol names. */
static int
as_read_symbol_list(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	uint32_t *symbols,
	size_t capacity,
	size_t *count)
{
	int accepted;
	int status;

	/* Reads names while commas follow. */
	*count = 0;
	while (1) {
		/* Refuses a list longer than the room for it. */
		if (*count >= capacity) {
			zc_error(ctx->diag, &ctx->loc, "too many symbols in one directive");
			return -1;
		}
		status = as_read_symbol_name(ctx, lex, &symbols[*count]);
		if (status != 0)
			return -1;
		(*count)++;
		accepted = as_lex_accept(lex, ',');
		if (!accepted)
			break;
	}

	/* Succeeded: the names were read. */
	return 0;
}

/* .globl .global .local .weak. */
static int
as_dir_binding(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	uint32_t symbols[AS_SYMBOL_LIST_MAX];
	struct as_symbol *symbol;
	size_t count;
	size_t index;
	int failed;
	int status;

	/* Reads the symbols the directive names. */
	status = as_read_symbol_list(ctx, lex, symbols, AS_SYMBOL_LIST_MAX, &count);
	if (status != 0)
		return -1;

	/* Gives each symbol the binding. */
	failed = 0;
	for (index = 0;
	     index < count;
	     index++) {
		symbol = zc_vec_at(&ctx->symbols, symbols[index] - 1);
		if (entry->argument == AS_BINDING_GLOBAL) {
			/* A symbol that was made weak cannot be made global. */
			if (symbol->binding_explicit && symbol->binding == ZC_STB_WEAK) {
				zc_error(ctx->diag, &ctx->loc, "symbol '%s' is already weak", symbol->name);
				failed = 1;
				continue;
			}
			symbol->binding = ZC_STB_GLOBAL;
		} else if (entry->argument == AS_BINDING_WEAK) {
			symbol->binding = ZC_STB_WEAK;
		} else {
			/* The linker merges a common symbol by its name, so one that .comm already made cannot be kept to this file. */
			if (symbol->defined && symbol->section == ZC_OBJ_COMMON) {
				zc_error(ctx->diag, &ctx->loc, "symbol '%s' is already common; .local must come before .comm", symbol->name);
				failed = 1;
				continue;
			}
			symbol->binding = ZC_STB_LOCAL;
		}
		symbol->binding_explicit = 1;
	}

	/* Reports a symbol that could not take the binding. */
	if (failed)
		return -1;

	/* Succeeded: every symbol has its binding. */
	return 0;
}

/* .hidden .protected .internal. */
static int
as_dir_visibility(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	uint32_t symbols[AS_SYMBOL_LIST_MAX];
	struct as_symbol *symbol;
	size_t count;
	size_t index;
	int status;

	/* Reads the symbols the directive names. */
	status = as_read_symbol_list(ctx, lex, symbols, AS_SYMBOL_LIST_MAX, &count);
	if (status != 0)
		return -1;

	/* Gives each symbol the visibility the directive stands for. */
	for (index = 0;
	     index < count;
	     index++) {
		symbol = zc_vec_at(&ctx->symbols, symbols[index] - 1);
		symbol->visibility = (unsigned char)entry->argument;
	}

	/* Succeeded: every symbol has its visibility. */
	return 0;
}

/* Reads "@name" or "%name" and picks the name from a list: 0, or -1 after a diagnostic. */
static int
as_read_at_name(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const char *const *names,
	size_t count,
	size_t *chosen)
{
	struct as_token token;
	size_t index;
	size_t name_length;
	int status;
	int different;

	/* The name begins with '@' or '%'. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_PUNCT ||
	    (token.punct != '@' &&
	     token.punct != '%')) {
		zc_error(ctx->diag, &ctx->loc, "expected '@' or '%%' and a name");
		return -1;
	}
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_NAME) {
		zc_error(ctx->diag, &ctx->loc, "expected a name after '@' or '%%'");
		return -1;
	}

	/* Looks the name up in the list. */
	for (index = 0;
	     index < count;
	     index++) {
		name_length = strlen(names[index]);
		if (name_length != token.length)
			continue;
		different = memcmp(names[index], token.text, token.length);
		if (different == 0) {
			*chosen = index;
			return 0;
		}
	}

	/* A name the list does not have. */
	zc_error(ctx->diag, &ctx->loc, "unknown name '%.*s'", (int)token.length, token.text);
	return -1;
}

/* Carries out .type. */
static int
as_dir_type(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	static const char *const names[] = { "function", "object", "notype", "tls_object" };
	static const unsigned char types[] = { ZC_STT_FUNC, ZC_STT_OBJECT, ZC_STT_NOTYPE, ZC_STT_TLS };
	struct as_symbol *symbol;
	size_t chosen;
	uint32_t id;
	int accepted;
	int status;

	ZC_UNUSED_PARAMETER(entry);

	/* Reads the symbol, a comma and the type's name. */
	status = as_read_symbol_name(ctx, lex, &id);
	if (status != 0)
		return -1;
	accepted = as_lex_accept(lex, ',');
	if (!accepted) {
		zc_error(ctx->diag, &ctx->loc, "expected ',' after the symbol of .type");
		return -1;
	}
	status = as_read_at_name(ctx, lex, names, ZC_COUNTOF(names), &chosen);
	if (status != 0)
		return -1;

	/* Gives the symbol the type. */
	symbol = zc_vec_at(&ctx->symbols, id - 1);
	symbol->type = types[chosen];

	/* Succeeded: the symbol has its type. */
	return 0;
}

/* Carries out .size. */
static int
as_dir_size(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	struct as_symbol *symbol;
	struct as_expr expr;
	uint32_t id;
	int accepted;
	int status;

	ZC_UNUSED_PARAMETER(entry);

	/* Reads the symbol, a comma and the size expression. */
	status = as_read_symbol_name(ctx, lex, &id);
	if (status != 0)
		return -1;
	accepted = as_lex_accept(lex, ',');
	if (!accepted) {
		zc_error(ctx->diag, &ctx->loc, "expected ',' after the symbol of .size");
		return -1;
	}
	status = as_parse_expr(ctx, lex, &expr);
	if (status != 0)
		return -1;

	/* Keeps the expression for the end, when the symbols' places are known. */
	symbol = zc_vec_at(&ctx->symbols, id - 1);
	symbol->has_size_expr = 1;
	symbol->size_expr = expr;

	/* Succeeded: the size is recorded. */
	return 0;
}

/* Pads the current section to a multiple of alignment: 0, or -1 after a diagnostic. */
static int
as_pad(
	struct as_ctx *ctx,
	uint64_t alignment,
	int has_fill,
	uint64_t fill,
	uint64_t max_skip)
{
	struct zc_obj_section *section;
	unsigned char *buffer;
	uint64_t offset;
	uint64_t padding;
	uint64_t remainder;
	int status;
	int is_code;

	section = zc_obj_section_at(ctx->obj, ctx->current);

	/* The padding depends on how long what comes before it is. */
	if (alignment > 1)
		as_note_varying(ctx);

	/* The section as a whole must be at least as aligned as the padding. */
	if (section->align < alignment)
		section->align = alignment;

	/* Works out how many bytes reach the next multiple. */
	offset = as_offset(ctx);
	remainder = offset & (alignment - 1);
	if (remainder == 0)
		return 0;
	padding = alignment - remainder;

	/* A maximum smaller than the padding means no padding at all. */
	if (max_skip != AS_NO_MAX_SKIP && padding > max_skip)
		return 0;

	/* Chooses the filling: the given byte, no-ops in code, or zeros. */
	buffer = zc_xmalloc((size_t)padding);
	is_code = 0;
	if (has_fill) {
		memset(buffer, (int)(fill & 0xff), (size_t)padding);
	} else if ((section->flags & ZC_SHF_EXECINSTR) != 0) {
		/* A CPU that has modes pads according to the mode in force. */
		if (ctx->ops->fill_code_at != NULL)
			status = ctx->ops->fill_code_at(ctx, buffer, (size_t)padding);
		else
			status = ctx->ops->fill_code(buffer, (size_t)padding);
		if (status < 0) {
			zc_error(ctx->diag, &ctx->loc, "cannot fill %lu bytes of code padding", (unsigned long)padding);
			free(buffer);
			return -1;
		}
		is_code = 1;
	} else {
		memset(buffer, 0, (size_t)padding);
	}

	/* Appends the padding to the section; no-op padding is instructions, any other is data. */
	ctx->writing_code = is_code;
	as_emit_bytes(ctx, buffer, (size_t)padding);
	ctx->writing_code = 0;
	free(buffer);

	/* Succeeded: the offset is aligned. */
	return 0;
}

/* .align .p2align .balign. */
static int
as_dir_align(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	struct as_token token;
	int64_t amount;
	int64_t fill;
	int64_t max_skip;
	uint64_t alignment;
	unsigned kind;
	int power_of_two;
	int has_fill;
	int has_max;
	int accepted;
	int status;

	/* Reads the alignment amount. */
	status = as_read_constant(ctx, lex, &amount);
	if (status != 0)
		return -1;

	/* .align counts bytes on x86_64 and powers of two on the other targets. */
	kind = entry->argument;
	if (kind == AS_ALIGN_NATIVE) {
		kind = AS_ALIGN_POWER;
		if (ctx->target->arch == ZC_ARCH_X86_64)
			kind = AS_ALIGN_BYTES;
	}

	/* Turns the amount into a byte count, refusing one that is not a power of two or is too large. */
	if (kind == AS_ALIGN_POWER) {
		if (amount < 0 || amount > (int64_t)AS_ALIGN_MAX_LOG2) {
			zc_error(ctx->diag, &ctx->loc, "alignment 2^%ld is out of range", (long)amount);
			return -1;
		}
		alignment = (uint64_t)1 << amount;
	} else {
		alignment = (uint64_t)amount;
		power_of_two = 0;
		if (amount > 0 && amount <= ((int64_t)1 << AS_ALIGN_MAX_LOG2))
			power_of_two = zc_is_power_of_two(alignment);
		if (!power_of_two) {
			zc_error(ctx->diag, &ctx->loc, "alignment %ld is not a power of two in range", (long)amount);
			return -1;
		}
	}

	/* An optional fill byte, then an optional maximum number of bytes to skip. */
	has_fill = 0;
	has_max = 0;
	fill = 0;
	max_skip = 0;
	accepted = as_lex_accept(lex, ',');
	if (accepted) {
		/* The fill may be left empty: ".p2align 4,,15". */
		status = as_lex_peek(lex, &token);
		if (status != 0)
			return -1;
		if (token.kind != AS_TOK_PUNCT || token.punct != ',') {
			status = as_read_constant(ctx, lex, &fill);
			if (status != 0)
				return -1;
			has_fill = 1;
		}
		accepted = as_lex_accept(lex, ',');
		if (accepted) {
			status = as_read_constant(ctx, lex, &max_skip);
			if (status != 0)
				return -1;
			if (max_skip < 0) {
				zc_error(ctx->diag, &ctx->loc, "maximum skip is negative");
				return -1;
			}
			has_max = 1;
		}
	}

	/* Pads. */
	if (has_max)
		status = as_pad(ctx, alignment, has_fill, (uint64_t)fill, (uint64_t)max_skip);
	else
		status = as_pad(ctx, alignment, has_fill, (uint64_t)fill, AS_NO_MAX_SKIP);
	if (status != 0)
		return -1;

	/* Succeeded: the offset is aligned. */
	return 0;
}

/* Writes one value of a data directive: bytes for a constant, a fixup for a symbol. */
static void
as_emit_data_value(
	struct as_ctx *ctx,
	const struct as_expr *expr,
	unsigned size)
{
	struct as_fixup fixup;
	unsigned char bytes[8];
	int64_t minimum;
	int64_t maximum;
	uint32_t relocation_type;
	unsigned bits;

	memset(bytes, 0, sizeof(bytes));

	/* A constant must fit the size, as a signed or an unsigned number; every 64-bit value fits eight bytes. */
	if (expr->is_constant) {
		if (size < 8) {
			bits = size * 8;
			minimum = -((int64_t)1 << (bits - 1));
			maximum = ((int64_t)1 << bits) - 1;
			if (expr->value < minimum || expr->value > maximum) {
				zc_error(ctx->diag, &ctx->loc, "value %ld does not fit in %u bytes", (long)expr->value, size);
				as_emit_bytes(ctx, bytes, size);
				return;
			}
		}

		/* Writes the value in the byte order of the target. */
		zc_put_endian(bytes, (uint64_t)expr->value, size, ctx->target->big_endian);
		as_emit_bytes(ctx, bytes, size);
		return;
	}

	/* A value with a symbol needs a relocation of the size and kind the target has. */
	relocation_type = ctx->ops->data_reloc(size, 0, expr->modifier);
	if (relocation_type == 0) {
		zc_error(ctx->diag, &ctx->loc, "no relocation for this data size");
		as_emit_bytes(ctx, bytes, size);
		return;
	}

	/* Leaves zeros to be patched, and asks for the fixup at their place. */
	memset(&fixup, 0, sizeof(fixup));
	fixup.offset = as_offset(ctx);
	fixup.reloc_type = relocation_type;
	fixup.expr = *expr;
	fixup.pc_relative = 0;
	fixup.size = size;
	fixup.flags = AS_FIXUP_DATA;
	as_emit_bytes(ctx, bytes, size);
	as_add_fixup(ctx, &fixup);
}

/* .byte .short ... .quad. */
static int
as_dir_data(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	struct as_expr expr;
	unsigned size;
	int accepted;
	int status;

	/* The size is fixed by the directive, but .word follows the target. */
	size = entry->argument;
	if (size == AS_DATA_WORD) {
		size = 4;
		if (ctx->target->arch == ZC_ARCH_X86_64 ||
		    ctx->target->arch == ZC_ARCH_I386 ||
		    ctx->target->arch == ZC_ARCH_PPC32 ||
		    ctx->target->arch == ZC_ARCH_PPC64 ||
		    ctx->target->arch == ZC_ARCH_M68K)
			size = 2;
	}

	/* An empty list writes nothing. */
	if (as_lex_at_end(lex))
		return 0;

	/* Writes each comma-separated value. */
	while (1) {
		status = as_parse_expr(ctx, lex, &expr);
		if (status != 0)
			return -1;
		as_emit_data_value(ctx, &expr, size);
		accepted = as_lex_accept(lex, ',');
		if (!accepted)
			break;
	}

	/* Succeeded: every value is written. */
	return 0;
}

/*
 * .float .single .double: each value a floating-point constant, written in the
 * byte order of the target as IEEE binary32 or binary64 (the entry's argument
 * is the size in bytes).
 */
static int
as_dir_float(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	struct zc_fp value;
	enum zc_fp_format format;
	unsigned char encoded[16];
	unsigned char bytes[8];
	size_t start;
	size_t end;
	size_t last;
	unsigned size;
	unsigned index;
	int status;

	/* The size picks the format. */
	size = entry->argument;
	format = ZC_FP_BINARY32;
	if (size == 8)
		format = ZC_FP_BINARY64;

	/* The lexer does not read a floating-point constant, so the operands are cut from the text here. */
	lex->has_peeked = 0;
	while (lex->position < lex->length && (lex->text[lex->position] == ' ' || lex->text[lex->position] == '\t'))
		lex->position++;

	/* An empty list writes nothing. */
	if (lex->position >= lex->length)
		return 0;

	/* Writes each comma-separated value. */
	while (1) {
		/* Takes the text up to the next comma, without the blanks around it. */
		while (lex->position < lex->length && (lex->text[lex->position] == ' ' || lex->text[lex->position] == '\t'))
			lex->position++;
		start = lex->position;
		end = start;
		while (end < lex->length && lex->text[end] != ',')
			end++;
		last = end;
		while (last > start && (lex->text[last - 1] == ' ' || lex->text[last - 1] == '\t'))
			last--;
		lex->position = end;

		/* Converts the constant, rounded to the format. */
		status = as_read_float(ctx, lex->text + start, last - start, format, &value);
		if (status != 0)
			return -1;
		zc_fp_encode(&value, format, encoded);

		/* A NaN is written with every bit set but the sign, which follows the text. */
		if (value.kind == ZC_FP_NAN) {
			memset(encoded, 0xff, size);
			if (!value.negative)
				encoded[size - 1] = 0x7f;
		}

		/* The encoding is little-endian; a big-endian target takes it reversed. */
		for (index = 0;
		     index < size;
		     index++) {
			if (ctx->target->big_endian)
				bytes[index] = encoded[size - 1 - index];
			else
				bytes[index] = encoded[index];
		}
		as_emit_bytes(ctx, bytes, size);

		/* A comma announces another value. */
		if (end >= lex->length)
			break;
		lex->position = end + 1;
	}

	/* Succeeded: every value is written. */
	return 0;
}

/*
 * Converts one operand of a floating-point data directive: an optional sign,
 * then "nan", "inf", "infinity", a hexadecimal or a decimal constant.  0, or -1 after
 * a diagnostic for text that is none of these or a value past the format.
 */
static int
as_read_float(
	struct as_ctx *ctx,
	const char *text,
	size_t length,
	enum zc_fp_format format,
	struct zc_fp *value)
{
	const char *digits;
	size_t count;
	unsigned status;
	int negative;
	int infinite;
	int not_number;
	int hexadecimal;

	/* Takes one sign off the front. */
	digits = text;
	count = length;
	negative = 0;
	if (count > 0 && (digits[0] == '+' || digits[0] == '-')) {
		if (digits[0] == '-')
			negative = 1;
		digits++;
		count--;
	}

	/* The name of a NaN, in either case. */
	not_number = as_float_word(digits, count, "nan");

	/* The names of the infinity, in either case. */
	infinite = as_float_word(digits, count, "inf");
	if (!infinite)
		infinite = as_float_word(digits, count, "infinity");

	/* The "0x" of a hexadecimal constant. */
	hexadecimal = 0;
	if (count > 2 && digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X'))
		hexadecimal = 1;

	/* Converts the constant; a NaN and an infinity need no conversion. */
	if (not_number) {
		memset(value, 0, sizeof(*value));
		value->kind = ZC_FP_NAN;
		status = ZC_FP_EXACT;
	} else if (infinite) {
		memset(value, 0, sizeof(*value));
		value->kind = ZC_FP_INFINITE;
		status = ZC_FP_EXACT;
	} else if (hexadecimal) {
		status = zc_fp_parse_hex(digits + 2, count - 2, format, value);
	} else {
		status = zc_fp_parse_decimal(digits, count, format, value);
	}

	/* Refuses text that is no constant. */
	if ((status & ZC_FP_INVALID) != 0) {
		zc_error(ctx->diag, &ctx->loc, "invalid floating-point constant '%.*s'", (int)length, text);
		return -1;
	}

	/* Refuses a value past the largest of the format. */
	if ((status & ZC_FP_OVERFLOW) != 0) {
		zc_error(ctx->diag, &ctx->loc, "floating-point constant '%.*s' is out of range", (int)length, text);
		return -1;
	}

	/* The sign also applies to a zero and an infinity. */
	value->negative = negative;

	/* Succeeded: the value. */
	return 0;
}

/* Tells whether the length bytes at text spell word, which is in lower case, in either case: 1 or 0. */
static int
as_float_word(
	const char *text,
	size_t length,
	const char *word)
{
	size_t word_length;
	size_t index;
	int character;

	/* The lengths must agree. */
	word_length = strlen(word);
	if (length != word_length)
		return 0;

	/* Compares the letters with the capitals folded. */
	for (index = 0;
	     index < length;
	     index++) {
		character = (unsigned char)text[index];
		if (character >= 'A' && character <= 'Z')
			character = character - 'A' + 'a';
		if (character != (unsigned char)word[index])
			return 0;
	}

	/* Succeeded: the same word. */
	return 1;
}

/* Appends count copies of fill to the current section, in pieces. */
static void
as_emit_zeros(
	struct as_ctx *ctx,
	uint64_t count,
	unsigned char fill)
{
	unsigned char chunk[4096];
	uint64_t piece;

	/* Writes the bytes 4096 at a time. */
	memset(chunk, fill, sizeof(chunk));
	while (count > 0) {
		piece = count;
		if (piece > sizeof(chunk))
			piece = sizeof(chunk);
		as_emit_bytes(ctx, chunk, (size_t)piece);
		count -= piece;
	}
}

/* .zero .skip .space. */
static int
as_dir_space(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	struct zc_obj_section *section;
	int64_t count;
	int64_t fill;
	int accepted;
	int status;

	ZC_UNUSED_PARAMETER(entry);

	/* Reads the number of bytes and the optional fill byte. */
	status = as_read_constant(ctx, lex, &count);
	if (status != 0)
		return -1;
	fill = 0;
	accepted = as_lex_accept(lex, ',');
	if (accepted) {
		status = as_read_constant(ctx, lex, &fill);
		if (status != 0)
			return -1;
	}

	/* A negative or absurd count is refused. */
	if (count < 0) {
		zc_error(ctx->diag, &ctx->loc, "negative space size");
		return -1;
	}

	/* A section with no contents in the file only grows, and a fill other than zero cannot be kept there. */
	section = zc_obj_section_at(ctx->obj, ctx->current);
	if (section->type == ZC_SHT_NOBITS) {
		if ((fill & 0xff) != 0) {
			zc_error(ctx->diag, &ctx->loc, "non-zero data in the NOBITS section '%s'", section->name);
			return -1;
		}
		if ((uint64_t)count > (((uint64_t)0x7fffUL << 32) | 0xffffffffUL) - section->size) {
			zc_error(ctx->diag, &ctx->loc, "section is too large");
			return -1;
		}
		section->size += (uint64_t)count;
		return 0;
	}

	/* A section with contents holds every byte, so the count is bounded. */
	if ((uint64_t)count > AS_SPACE_MAX) {
		zc_error(ctx->diag, &ctx->loc, "space of %ld bytes is too large", (long)count);
		return -1;
	}
	as_emit_zeros(ctx, (uint64_t)count, (unsigned char)(fill & 0xff));

	/* Succeeded: the space is reserved. */
	return 0;
}

/* .org offset[, fill]: moves forward to an offset of the section, filling the gap. */
static int
as_dir_org(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	struct zc_obj_section *section;
	int64_t target;
	int64_t fill;
	uint64_t offset;
	uint64_t gap;
	int accepted;
	int status;

	ZC_UNUSED_PARAMETER(entry);

	/* The gap depends on how long what comes before it is. */
	as_note_varying(ctx);

	/* The new offset counts from the start of the section, and may be a distance between labels. */
	status = as_read_constant(ctx, lex, &target);
	if (status != 0)
		return -1;
	fill = 0;
	accepted = as_lex_accept(lex, ',');
	if (accepted) {
		status = as_read_constant(ctx, lex, &fill);
		if (status != 0)
			return -1;
	}

	/* The location only moves forward. */
	offset = as_offset(ctx);
	if (target < 0 || (uint64_t)target < offset) {
		zc_error(ctx->diag, &ctx->loc, ".org cannot move backwards (the offset is already %lu)", (unsigned long)offset);
		return -1;
	}
	gap = (uint64_t)target - offset;

	/* A section with no contents in the file only grows. */
	section = zc_obj_section_at(ctx->obj, ctx->current);
	if (section->type == ZC_SHT_NOBITS) {
		if ((uint64_t)target > (((uint64_t)0x7fffUL << 32) | 0xffffffffUL)) {
			zc_error(ctx->diag, &ctx->loc, "section is too large");
			return -1;
		}
		section->size = (uint64_t)target;
		return 0;
	}

	/* A section with contents holds every byte, so the gap is bounded; the gap is filled with the byte, in code too. */
	if (gap > AS_SPACE_MAX) {
		zc_error(ctx->diag, &ctx->loc, ".org to %ld is too far", (long)target);
		return -1;
	}
	as_emit_zeros(ctx, gap, (unsigned char)(fill & 0xff));

	/* Succeeded: the location is at the offset. */
	return 0;
}

/* .fill repeat[, size[, value]]: writes the value as size bytes, repeat times. */
static int
as_dir_fill(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	struct zc_obj_section *section;
	unsigned char unit[8];
	unsigned char chunk[4096];
	int64_t repeat;
	int64_t size;
	int64_t value;
	uint64_t index;
	uint64_t total;
	uint64_t piece;
	uint64_t whole;
	uint64_t bits;
	int accepted;
	int status;

	ZC_UNUSED_PARAMETER(entry);

	/* Reads the count, then the optional size of one unit and its value. */
	status = as_read_constant(ctx, lex, &repeat);
	if (status != 0)
		return -1;
	size = 1;
	value = 0;
	accepted = as_lex_accept(lex, ',');
	if (accepted) {
		status = as_read_constant(ctx, lex, &size);
		if (status != 0)
			return -1;
		accepted = as_lex_accept(lex, ',');
		if (accepted) {
			status = as_read_constant(ctx, lex, &value);
			if (status != 0)
				return -1;
		}
	}

	/* Refuses a count or a size that makes no sense. */
	if (repeat < 0) {
		zc_error(ctx->diag, &ctx->loc, "negative repeat count");
		return -1;
	}
	if (size < 1 || size > (int64_t)AS_FILL_UNIT_MAX) {
		zc_error(ctx->diag, &ctx->loc, "the size of .fill must be from 1 to %u", AS_FILL_UNIT_MAX);
		return -1;
	}

	/* The unit holds the low size bytes of the value in the byte order of the target, a byte at a time because the sizes are not only 1, 2, 4 and 8. */
	memset(unit, 0, sizeof(unit));
	bits = (uint64_t)value;
	for (index = 0;
	     index < (uint64_t)size;
	     index++) {
		if (ctx->target->big_endian)
			unit[(uint64_t)size - 1 - index] = (unsigned char)((bits >> (8 * index)) & 0xff);
		else
			unit[index] = (unsigned char)((bits >> (8 * index)) & 0xff);
	}

	/* A section with no contents in the file only grows, and only by zeros. */
	section = zc_obj_section_at(ctx->obj, ctx->current);
	if (section->type == ZC_SHT_NOBITS) {
		for (index = 0;
		     index < (uint64_t)size;
		     index++) {
			if (unit[index] == 0)
				continue;
			zc_error(ctx->diag, &ctx->loc, "non-zero data in the NOBITS section '%s'", section->name);
			return -1;
		}
		if ((uint64_t)repeat > ((((uint64_t)0x7fffUL << 32) | 0xffffffffUL) - section->size) / (uint64_t)size) {
			zc_error(ctx->diag, &ctx->loc, "section is too large");
			return -1;
		}
		section->size += (uint64_t)repeat * (uint64_t)size;
		return 0;
	}

	/* A section with contents holds every byte, so the total is bounded. */
	if ((uint64_t)repeat > AS_SPACE_MAX / (uint64_t)size) {
		zc_error(ctx->diag, &ctx->loc, ".fill of %ld units is too large", (long)repeat);
		return -1;
	}

	/* Writes the units in pieces of as many whole units as the buffer holds. */
	whole = (uint64_t)sizeof(chunk) / (uint64_t)size * (uint64_t)size;
	for (index = 0;
	     index < whole;
	     index += (uint64_t)size)
		memcpy(chunk + index, unit, (size_t)size);
	total = (uint64_t)repeat * (uint64_t)size;
	while (total > 0) {
		piece = total;
		if (piece > whole)
			piece = whole;
		as_emit_bytes(ctx, chunk, (size_t)piece);
		total -= piece;
	}

	/* Succeeded: the units are written. */
	return 0;
}

/* .ascii .asciz .string. */
static int
as_dir_string(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	struct as_token token;
	unsigned char terminator;
	int accepted;
	int status;

	terminator = 0;

	/* Writes each string; .asciz and .string end each with a zero byte. */
	while (1) {
		status = as_lex_next(lex, &token);
		if (status != 0)
			return -1;
		if (token.kind != AS_TOK_STRING) {
			zc_error(ctx->diag, &ctx->loc, "expected a quoted string");
			return -1;
		}
		as_emit_bytes(ctx, (const unsigned char *)token.string, token.string_length);
		if (entry->argument == AS_STRING_TERMINATED)
			as_emit_bytes(ctx, &terminator, 1);
		accepted = as_lex_accept(lex, ',');
		if (!accepted)
			break;
	}

	/* Succeeded: every string is written. */
	return 0;
}

/* .include "file". */
static int
as_dir_include(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	struct as_token token;
	struct zc_buf path;
	struct zc_buf opened_path;
	struct zc_loc saved_loc;
	FILE *file;
	unsigned char *bytes;
	long file_size;
	size_t size;
	size_t read_count;
	int at_end;
	int status;

	ZC_UNUSED_PARAMETER(entry);

	/* Reads the file name and keeps a terminated copy, because the lexer frees its string at the next token. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_STRING) {
		zc_error(ctx->diag, &ctx->loc, "expected a quoted file name");
		return -1;
	}
	zc_buf_init(&path);
	zc_buf_append(&path, token.string, token.string_length);
	zc_buf_putc(&path, 0);

	/* Nothing else may follow the file name on the statement. */
	at_end = as_lex_at_end(lex);
	if (at_end == 0) {
		zc_error(ctx->diag, &ctx->loc, ".include: unexpected trailing tokens");
		zc_buf_free(&path);
		return -1;
	}

	/* Limits nesting so a file that includes itself stops cleanly. */
	if (ctx->include_depth >= AS_INCLUDE_DEPTH_MAX) {
		zc_error(ctx->diag, &ctx->loc, ".include: nested too deeply");
		zc_buf_free(&path);
		return -1;
	}

	/* Opens the file in the current directory or the -I directories. */
	zc_buf_init(&opened_path);
	file = as_incbin_open(ctx, (const char *)path.data, &opened_path);
	if (file == NULL) {
		zc_error(ctx->diag, &ctx->loc, ".include: cannot open '%s' (searched the current directory and %lu include directories)", (const char *)path.data, (unsigned long)ctx->include_dir_count);
		zc_buf_free(&opened_path);
		zc_buf_free(&path);
		return -1;
	}

	/* Measures the file, and refuses one too large to hold in memory. */
	status = fseek(file, 0, SEEK_END);
	file_size = -1;
	if (status == 0)
		file_size = ftell(file);
	if (file_size < 0) {
		zc_error(ctx->diag, &ctx->loc, ".include: cannot read '%s'", (const char *)path.data);
		fclose(file);
		zc_buf_free(&opened_path);
		zc_buf_free(&path);
		return -1;
	}
	if ((unsigned long)file_size > AS_INCBIN_MAX) {
		zc_error(ctx->diag, &ctx->loc, ".include: file is too large");
		fclose(file);
		zc_buf_free(&opened_path);
		zc_buf_free(&path);
		return -1;
	}
	size = (size_t)file_size;

	/* Reads the whole file; an empty file adds nothing. */
	if (size == 0) {
		fclose(file);
		zc_buf_free(&opened_path);
		zc_buf_free(&path);
		return 0;
	}
	status = fseek(file, 0, SEEK_SET);
	if (status != 0) {
		zc_error(ctx->diag, &ctx->loc, ".include: cannot read '%s'", (const char *)path.data);
		fclose(file);
		zc_buf_free(&opened_path);
		zc_buf_free(&path);
		return -1;
	}
	bytes = zc_xmalloc(size);
	read_count = fread(bytes, 1, size, file);
	fclose(file);
	if (read_count != size) {
		zc_error(ctx->diag, &ctx->loc, ".include: cannot read '%s'", (const char *)path.data);
		free(bytes);
		zc_buf_free(&opened_path);
		zc_buf_free(&path);
		return -1;
	}

	/* Assembles the included file while keeping the caller's location. */
	saved_loc = ctx->loc;
	ctx->include_depth++;
	status = as_include_text(ctx, (const char *)opened_path.data, (const char *)bytes, size);
	ctx->include_depth--;
	ctx->loc = saved_loc;

	free(bytes);
	zc_buf_free(&opened_path);
	zc_buf_free(&path);
	return status;
}

/* .incbin "file"[, skip[, count]]. */
static int
as_dir_incbin(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	struct as_token token;
	struct zc_buf path;
	int64_t skip;
	int64_t count;
	int has_count;
	int accepted;
	int status;

	ZC_UNUSED_PARAMETER(entry);

	/* Reads the file name and keeps a terminated copy, because the lexer frees its string at the next token. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_STRING) {
		zc_error(ctx->diag, &ctx->loc, "expected a quoted file name");
		return -1;
	}
	zc_buf_init(&path);
	zc_buf_append(&path, token.string, token.string_length);
	zc_buf_putc(&path, 0);

	/* Reads the optional number of bytes to skip and the optional number of bytes to take. */
	skip = 0;
	count = 0;
	has_count = 0;
	accepted = as_lex_accept(lex, ',');
	if (accepted) {
		status = as_read_constant(ctx, lex, &skip);
		if (status != 0) {
			zc_buf_free(&path);
			return -1;
		}

		accepted = as_lex_accept(lex, ',');
		if (accepted) {
			status = as_read_constant(ctx, lex, &count);
			if (status != 0) {
				zc_buf_free(&path);
				return -1;
			}

			has_count = 1;
		}
	}

	/* Appends the chosen part of the file to the current section. */
	status = as_incbin_emit(ctx, (const char *)path.data, skip, has_count, count);
	zc_buf_free(&path);
	if (status != 0)
		return -1;

	/* Succeeded: the file's bytes are in the section. */
	return 0;
}

/*
 * Opens one candidate path of an .incbin: the file when it is a regular
 * file, NULL when it cannot be opened or is something else (a directory).
 */
static FILE *
as_incbin_try(
	const char *path)
{
	struct stat info;
	FILE *file;
	int status;

	/* Opens it, and refuses what is not a regular file so the search goes on. */
	file = fopen(path, "rb");
	if (file == NULL)
		return NULL;

	status = fstat(fileno(file), &info);
	if (status != 0 || !S_ISREG(info.st_mode)) {
		fclose(file);
		return NULL;
	}

	/* Succeeded: a regular file. */
	return file;
}

/*
 * Opens the file of an .incbin or .include, in the order of the other
 * assemblers: a path that starts with '/' as it is, otherwise the current
 * directory and then the include directories in order.  When opened_path is
 * not NULL, stores the NUL-terminated path that opened.  Returns the open
 * file, or NULL when none of the places has it.
 */
static FILE *
as_incbin_open(
	const struct as_ctx *ctx,
	const char *path,
	struct zc_buf *opened_path)
{
	struct zc_buf candidate;
	FILE *file;
	size_t index;

	/* A path from the root is the only place to look. */
	if (path[0] == '/') {
		file = as_incbin_try(path);
		if (file != NULL && opened_path != NULL) {
			zc_buf_puts(opened_path, path);
			zc_buf_putc(opened_path, 0);
		}
		return file;
	}

	/* The current directory comes first. */
	file = as_incbin_try(path);
	if (file != NULL) {
		if (opened_path != NULL) {
			zc_buf_puts(opened_path, path);
			zc_buf_putc(opened_path, 0);
		}
		return file;
	}

	/* Looks in each include directory in the order given. */
	for (index = 0;
	     index < ctx->include_dir_count;
	     index++) {
		zc_buf_init(&candidate);
		zc_buf_puts(&candidate, ctx->include_dirs[index]);
		zc_buf_putc(&candidate, '/');
		zc_buf_puts(&candidate, path);
		zc_buf_putc(&candidate, 0);
		file = as_incbin_try((const char *)candidate.data);
		if (file != NULL) {
			if (opened_path != NULL)
				zc_buf_append(opened_path, candidate.data, candidate.length);
			zc_buf_free(&candidate);
			return file;
		}
		zc_buf_free(&candidate);
	}

	/* Not found anywhere. */
	return NULL;
}

/* Appends skip bytes onward of a file (count of them when has_count) to the current section: 0, or -1 after a diagnostic. */
static int
as_incbin_emit(
	struct as_ctx *ctx,
	const char *path,
	int64_t skip,
	int has_count,
	int64_t count)
{
	FILE *file;
	unsigned char *bytes;
	long file_size;
	uint64_t size;
	uint64_t take;
	size_t read_count;
	int status;

	/* Opens the file, in the places the directive searches. */
	file = as_incbin_open(ctx, path, NULL);
	if (file == NULL) {
		zc_error(ctx->diag, &ctx->loc, ".incbin: cannot open '%s' (searched the current directory and %lu include directories)", path, (unsigned long)ctx->include_dir_count);
		return -1;
	}

	/* Measures the file, and refuses one too large to hold in memory. */
	status = fseek(file, 0, SEEK_END);
	file_size = -1;
	if (status == 0)
		file_size = ftell(file);
	if (file_size < 0) {
		zc_error(ctx->diag, &ctx->loc, ".incbin: cannot read '%s'", path);
		fclose(file);
		return -1;
	}
	if ((unsigned long)file_size > AS_INCBIN_MAX) {
		zc_error(ctx->diag, &ctx->loc, ".incbin: file is too large");
		fclose(file);
		return -1;
	}
	size = (uint64_t)file_size;

	/* The part asked for has to lie inside the file. */
	if (skip < 0 || (uint64_t)skip > size) {
		zc_error(ctx->diag, &ctx->loc, ".incbin: skip/count is out of the file");
		fclose(file);
		return -1;
	}
	take = size - (uint64_t)skip;
	if (has_count != 0) {
		if (count < 0 || (uint64_t)count > take) {
			zc_error(ctx->diag, &ctx->loc, ".incbin: skip/count is out of the file");
			fclose(file);
			return -1;
		}

		take = (uint64_t)count;
	}

	/* Reads the part into memory; an empty part adds nothing. */
	if (take == 0) {
		fclose(file);
		return 0;
	}
	status = fseek(file, (long)skip, SEEK_SET);
	if (status != 0) {
		zc_error(ctx->diag, &ctx->loc, ".incbin: cannot read '%s'", path);
		fclose(file);
		return -1;
	}
	bytes = zc_xmalloc((size_t)take);
	read_count = fread(bytes, 1, (size_t)take, file);
	fclose(file);
	if (read_count != (size_t)take) {
		zc_error(ctx->diag, &ctx->loc, ".incbin: cannot read '%s'", path);
		free(bytes);
		return -1;
	}

	/* Puts the bytes in the current section as they are; no relocation comes with them. */
	as_emit_bytes(ctx, bytes, (size_t)take);
	free(bytes);

	/* Succeeded: the bytes are appended. */
	return 0;
}

/* .comm .lcomm. */
static int
as_dir_comm(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	struct as_symbol *symbol;
	struct zc_obj_section *bss;
	int64_t size;
	int64_t alignment;
	uint32_t id;
	uint32_t bss_index;
	uint32_t saved;
	int power_of_two;
	int is_local;
	int accepted;
	int status;

	/* Reads the symbol, its size and the optional alignment. */
	status = as_read_symbol_name(ctx, lex, &id);
	if (status != 0)
		return -1;
	accepted = as_lex_accept(lex, ',');
	if (!accepted) {
		zc_error(ctx->diag, &ctx->loc, "expected ',' and a size");
		return -1;
	}
	status = as_read_constant(ctx, lex, &size);
	if (status != 0)
		return -1;
	alignment = 1;
	accepted = as_lex_accept(lex, ',');
	if (accepted) {
		status = as_read_constant(ctx, lex, &alignment);
		if (status != 0)
			return -1;
	}

	/* The size and the alignment must make sense. */
	if (size < 0) {
		zc_error(ctx->diag, &ctx->loc, "negative size");
		return -1;
	}
	power_of_two = 0;
	if (alignment > 0 && alignment <= ((int64_t)1 << AS_ALIGN_MAX_LOG2))
		power_of_two = zc_is_power_of_two((uint64_t)alignment);
	if (!power_of_two) {
		zc_error(ctx->diag, &ctx->loc, "alignment %ld is not a power of two in range", (long)alignment);
		return -1;
	}

	/* A symbol that has a place cannot be made a common one. */
	symbol = zc_vec_at(&ctx->symbols, id - 1);
	if (symbol->defined) {
		zc_error(ctx->diag, &ctx->loc, "symbol '%s' is already defined", symbol->name);
		return -1;
	}

	/* .comm of a symbol .local named is an object of this file alone, which takes room in .bss as .lcomm does. */
	is_local = 1;
	if (entry->argument == AS_COMM_COMMON) {
		is_local = 0;
		if (symbol->binding_explicit && symbol->binding == ZC_STB_LOCAL)
			is_local = 1;

		/* Either way the symbol is data, unless .type said otherwise. */
		if (symbol->type == ZC_STT_NOTYPE)
			symbol->type = ZC_STT_OBJECT;
	}

	/* The linker merges a common symbol by its name, which a temporary name does not keep. */
	if (!is_local && symbol->temporary) {
		zc_error(ctx->diag, &ctx->loc, "temporary symbol '%s' cannot be common without .local before .comm", symbol->name);
		return -1;
	}

	/* A common symbol is global, so .comm would silently undo the weak binding. */
	if (!is_local && symbol->binding_explicit && symbol->binding == ZC_STB_WEAK) {
		zc_error(ctx->diag, &ctx->loc, "symbol '%s' is already weak", symbol->name);
		return -1;
	}

	/* A common symbol is global, with the alignment in place of its value, and is merged by the linker. */
	if (!is_local) {
		symbol->defined = 1;
		symbol->section = ZC_OBJ_COMMON;
		symbol->value = (uint64_t)alignment;
		symbol->size = (uint64_t)size;
		symbol->binding = ZC_STB_GLOBAL;
		symbol->binding_explicit = 1;
		symbol->defined_at = ctx->loc;
		return 0;
	}

	/* A local common symbol takes room in .bss, aligned. */
	bss_index = as_section_get(ctx, ".bss", ZC_OBJ_NONE, 0, 0, 0, 0);
	if (bss_index == ZC_OBJ_NONE)
		return -1;
	saved = ctx->current;
	ctx->current = bss_index;
	status = as_pad(ctx, (uint64_t)alignment, 0, 0, AS_NO_MAX_SKIP);
	if (status != 0) {
		ctx->current = saved;
		return -1;
	}

	/* Defines the symbol at the aligned place and reserves its bytes. */
	bss = zc_obj_section_at(ctx->obj, bss_index);
	symbol = zc_vec_at(&ctx->symbols, id - 1);
	symbol->defined = 1;
	symbol->section = bss_index;
	symbol->value = bss->size;
	symbol->varying_before = as_varying_count(ctx, bss_index);
	symbol->size = (uint64_t)size;
	symbol->defined_at = ctx->loc;
	bss->size += (uint64_t)size;
	ctx->current = saved;

	/* Succeeded: the symbol is a local object in .bss. */
	return 0;
}

/* .set .equ. */
static int
as_dir_set(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	struct as_expr expr;
	uint32_t id;
	int accepted;
	int status;

	ZC_UNUSED_PARAMETER(entry);

	/* Reads the symbol, a comma and the value. */
	status = as_read_symbol_name(ctx, lex, &id);
	if (status != 0)
		return -1;
	accepted = as_lex_accept(lex, ',');
	if (!accepted) {
		zc_error(ctx->diag, &ctx->loc, "expected ',' and a value");
		return -1;
	}
	status = as_parse_expr(ctx, lex, &expr);
	if (status != 0)
		return -1;

	/* Gives the symbol the value, in place of an earlier one from .set, .equ or =. */
	status = as_symbol_assign(ctx, id, &expr);
	if (status != 0)
		return -1;

	/* Succeeded: the symbol is set. */
	return 0;
}

/* Carries out .file. */
static int
as_dir_file(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	struct as_token token;
	int status;

	ZC_UNUSED_PARAMETER(entry);

	/* Reads the first operand: the file name, or the number of a file in a debug table. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;

	/* A quoted name becomes the file symbol of the object. */
	if (token.kind == AS_TOK_STRING) {
		ctx->file_symbol = zc_intern_text(&ctx->names, token.string, token.string_length);
		return 0;
	}

	/* The debug-table form carries the file number first; the whole directive is dropped. */
	if (token.kind == AS_TOK_NUMBER) {
		lex->position = lex->length;
		lex->has_peeked = 0;
		return 0;
	}

	/* Anything else is not a file name. */
	zc_error(ctx->diag, &ctx->loc, "expected a file name");
	return -1;
}

/* Tells whether a pool word may serve every request of the same value: a number, or a symbol with nothing added to it. */
static int
as_literal_shareable(
	const struct as_expr *expr)
{
	/* A number is its value. */
	if (expr->is_constant)
		return 1;

	/* A symbol alone is its address; any addend, difference or modifier makes the word one request's own. */
	if (expr->symbol != 0 && expr->minus_symbol == 0 && expr->value == 0 && expr->modifier == 0)
		return 1;

	/* Any other expression is not shared. */
	return 0;
}

/* Tells whether two expressions stand for the same value, symbol for symbol. */
static int
as_literal_same_expr(
	const struct as_expr *first,
	const struct as_expr *second)
{
	/* The symbols, the constant and the modifier must all agree. */
	if (first->symbol != second->symbol)
		return 0;
	if (first->minus_symbol != second->minus_symbol)
		return 0;
	if (first->value != second->value)
		return 0;
	if (first->is_constant != second->is_constant)
		return 0;
	if (first->modifier != second->modifier)
		return 0;

	/* The two expressions are the same. */
	return 1;
}

/* .ltorg .pool: writes the words of the literal pool asked for so far here. */
static int
as_dir_ltorg(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	/* Writes the pool of the current section at this place. */
	as_literal_flush(ctx);

	/* Succeeded: the pool is written. */
	return 0;
}

/* .ident .loc .cfi_*. */
static int
as_dir_ignore(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(entry);

	/* Skips the rest of the statement unread, so odd arguments cannot be errors. */
	lex->position = lex->length;
	lex->has_peeked = 0;

	/* Succeeded: the directive is accepted and dropped. */
	return 0;
}

/* Carries out .err: an error that needs no text after it. */
static int
as_dir_err(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	ZC_UNUSED_PARAMETER(lex);
	ZC_UNUSED_PARAMETER(entry);

	/* Reports the error; whatever follows is not read, because the statement has failed. */
	zc_error(ctx->diag, &ctx->loc, ".err encountered");
	return -1;
}

/*
 * Reads the quoted string that .error, .warning and .print take, as a copy
 * (the lexer frees its own at the next token): 0 with *text (to be freed) and
 * *length; 1 with nothing read when more text follows the string, which the
 * statement reports; or -1 after a diagnostic.
 */
static int
as_read_message_string(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const char *complaint,
	char **text,
	size_t *length)
{
	struct as_token token;
	char *copy;
	int at_end;
	int status;

	/* The operand is a quoted string. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_STRING) {
		zc_error(ctx->diag, &ctx->loc, "%s", complaint);
		return -1;
	}

	/* Keeps the bytes past the next token. */
	copy = zc_xmalloc(token.string_length + 1);
	if (token.string_length != 0)
		memcpy(copy, token.string, token.string_length);
	copy[token.string_length] = '\0';
	*length = token.string_length;

	/* Text after the string is reported by the statement, and the directive does nothing then. */
	at_end = as_lex_at_end(lex);
	if (!at_end) {
		free(copy);
		return 1;
	}

	/* Succeeded: the copy. */
	*text = copy;
	return 0;
}

/* Carries out .error and .warning: the quoted message, or a fixed one when none is given. */
static int
as_dir_message(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	const char *complaint;
	char *text;
	size_t length;
	int at_end;
	int status;

	/* Without an operand the directive says only that it was invoked. */
	at_end = as_lex_at_end(lex);
	if (at_end) {
		if (entry->argument == AS_MESSAGE_ERROR) {
			zc_error(ctx->diag, &ctx->loc, ".error directive invoked in source file");
			return -1;
		}
		zc_warning(ctx->diag, &ctx->loc, ".warning directive invoked in source file");
		return 0;
	}

	/* Reads the string, whose escapes the lexer has already resolved. */
	if (entry->argument == AS_MESSAGE_ERROR)
		complaint = "the operand of .error must be a quoted string";
	else
		complaint = "the operand of .warning must be a quoted string";
	status = as_read_message_string(ctx, lex, complaint, &text, &length);
	if (status < 0)
		return -1;
	if (status > 0)
		return 0;

	/* Gives the message. */
	if (entry->argument == AS_MESSAGE_ERROR) {
		zc_error(ctx->diag, &ctx->loc, "%.*s", (int)length, text);
		free(text);
		return -1;
	}
	zc_warning(ctx->diag, &ctx->loc, "%.*s", (int)length, text);
	free(text);
	return 0;
}

/* Carries out .print: writes the quoted string and a newline to the standard output. */
static int
as_dir_print(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct as_directive_entry *entry)
{
	char *text;
	size_t length;
	int status;

	ZC_UNUSED_PARAMETER(entry);

	/* Reads the string. */
	status = as_read_message_string(ctx, lex, "expected a quoted string after .print", &text, &length);
	if (status < 0)
		return -1;
	if (status > 0)
		return 0;

	/* A trial pass is muted, so the real pass is the one that writes; it is kept from being skipped. */
	if (ctx->diag->muted) {
		ctx->print_seen = 1;
		free(text);
		return 0;
	}

	/* Writes the text. */
	fwrite(text, 1, length, stdout);
	fputc('\n', stdout);
	free(text);
	return 0;
}

/* Reads what the 'G' flag is followed by: ",group" and optionally ",comdat": 0, or -1 after a diagnostic. */
static int
as_read_group(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	char **group_name,
	int *comdat)
{
	char *option;
	int accepted;
	int status;

	/* The name of the group follows. */
	accepted = as_lex_accept(lex, ',');
	if (!accepted) {
		zc_error(ctx->diag, &ctx->loc, "the 'G' flag needs the name of a group");
		return -1;
	}
	status = as_read_section_name(ctx, lex, group_name);
	if (status != 0)
		return -1;

	/* The word comdat makes the group one of which the linker keeps a single copy. */
	*comdat = 0;
	accepted = as_lex_accept(lex, ',');
	if (!accepted)
		return 0;
	status = as_read_section_name(ctx, lex, &option);
	if (status != 0) {
		free(*group_name);
		*group_name = NULL;
		return -1;
	}
	if (strcmp(option, "comdat") != 0) {
		zc_error(ctx->diag, &ctx->loc, "unknown group option '%s'", option);
		free(option);
		free(*group_name);
		*group_name = NULL;
		return -1;
	}
	free(option);
	*comdat = 1;

	/* Succeeded: the group and its kind. */
	return 0;
}

/*
 * Returns the index of the section of the group of a name, made the first time the name comes, which is before its
 * first member as the ELF specification wants.
 *
 * The group section holds the flags word and then the index of each member, in the byte order of the target.  Until the
 * symbols are written, its sh_info is the assembler's symbol id of the signature; as_finish turns it into the object's.
 */
static uint32_t
as_group_get(
	struct as_ctx *ctx,
	const char *group_name,
	int comdat)
{
	struct zc_obj_section *group;
	struct as_symbol *signature;
	uint32_t signature_id;
	uint32_t index;

	/* The signature of the group is a symbol of the object named like the group; naming the group is no use of the symbol. */
	signature_id = as_symbol_lookup(ctx, group_name, strlen(group_name));
	signature = zc_vec_at(&ctx->symbols, signature_id - 1);
	signature->keep = 1;

	/* Looks for the group of this signature, which an earlier .section made. */
	for (index = 1;
	     index < ctx->obj->sections.count;
	     index++) {
		group = zc_obj_section_at(ctx->obj, index);
		if (group->type == ZC_SHT_GROUP && group->info == signature_id)
			return index;
	}

	/* The first section of a group makes it: the flags word, 4-byte entries. */
	index = zc_obj_add_section(ctx->obj, ".group", ZC_SHT_GROUP, 0, 4, 4);
	group = zc_obj_section_at(ctx->obj, index);
	group->info = signature_id;
	zc_buf_put_endian(&group->data, comdat ? ZC_GRP_COMDAT : 0, 4, ctx->target->big_endian);
	group->size = group->data.length;

	/* Succeeded: the new group. */
	return index;
}

/* Reads the flags string of .section. */
static int
as_parse_section_flags(
	struct as_ctx *ctx,
	const char *text,
	size_t length,
	uint64_t *flags)
{
	uint64_t result;
	size_t index;

	/* Adds the bit each letter stands for. */
	result = 0;
	for (index = 0;
	     index < length;
	     index++) {
		switch (text[index]) {
		case 'a':
			result |= ZC_SHF_ALLOC;
			break;

		case 'w':
			result |= ZC_SHF_WRITE;
			break;

		case 'x':
			result |= ZC_SHF_EXECINSTR;
			break;

		case 'M':
			result |= ZC_SHF_MERGE;
			break;

		case 'S':
			result |= ZC_SHF_STRINGS;
			break;

		case 'T':
			result |= ZC_SHF_TLS;
			break;

		case 'G':
			result |= ZC_SHF_GROUP;
			break;

		case 'R':
			result |= ZC_SHF_GNU_RETAIN;
			break;

		default:
			zc_error(ctx->diag, &ctx->loc, "unsupported section flag '%c'", text[index]);
			return -1;
		}
	}

	/* Succeeded: the flags. */
	*flags = result;
	return 0;
}

/* Reads the @type of .section. */
static int
as_parse_section_type(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	uint32_t *type)
{
	static const char *const names[] = { "progbits", "nobits", "note", "init_array", "fini_array", "preinit_array" };
	static const uint32_t types[] = {
		ZC_SHT_PROGBITS, ZC_SHT_NOBITS, ZC_SHT_NOTE,
		ZC_SHT_INIT_ARRAY, ZC_SHT_FINI_ARRAY, ZC_SHT_PREINIT_ARRAY
	};
	size_t chosen;
	int status;

	/* Reads "@name" or "%name" and maps the name to the type. */
	status = as_read_at_name(ctx, lex, names, ZC_COUNTOF(names), &chosen);
	if (status != 0)
		return -1;
	*type = types[chosen];

	/* Succeeded: the type. */
	return 0;
}

/*
 * Returns the object section of a name in the group of an index, or in none (ZC_OBJ_NONE), creating it with its
 * defaults or the given flags.
 *
 * Sections of one name in different groups are different sections, and so are
 * a retained one (the flag R) and one that is not.  A directive without flags
 * means the one that is not retained, as in GNU as.
 */
static uint32_t
as_section_get(
	struct as_ctx *ctx,
	const char *name,
	uint32_t group_index,
	uint32_t type,
	uint64_t flags,
	uint64_t entry_size,
	int explicit_flags)
{
	const struct as_section_default *row;
	const struct zc_obj_section *existing;
	struct zc_obj_section *group;
	uint32_t index;
	uint64_t retain;
	int different;

	/* The linker keeps a retained section whatever refers to it, so its bytes never share a section with others. */
	retain = flags & ZC_SHF_GNU_RETAIN;

	/* A section that exists is reused; naming it again with other flags is a mistake. */
	for (index = 1;
	     index < ctx->obj->sections.count;
	     index++) {
		existing = zc_obj_section_at(ctx->obj, index);
		different = strcmp(existing->name, name);
		if (different != 0 || existing->group != group_index)
			continue;
		if ((existing->flags & ZC_SHF_GNU_RETAIN) != retain)
			continue;
		if (explicit_flags) {
			if (existing->type != type || existing->flags != flags) {
				zc_error(ctx->diag, &ctx->loc, "section flags changed for '%s'", name);
				return ZC_OBJ_NONE;
			}
		}
		return index;
	}

	/* A new section takes the usual flags of its name unless the directive gave them. */
	if (!explicit_flags) {
		type = ZC_SHT_PROGBITS;
		flags = 0;
		row = as_section_default_for(name);
		if (row != NULL) {
			type = row->type;
			flags = row->flags;
		} else {
			zc_warning(ctx->diag, &ctx->loc, "section flags not specified for '%s'", name);
		}
	}

	/* A section of strings with no stated entry size has one-byte characters. */
	if ((flags & ZC_SHF_STRINGS) != 0 && entry_size == 0)
		entry_size = 1;

	/* Makes the section. */
	index = zc_obj_add_section(ctx->obj, name, type, flags, 1, entry_size);

	/* Adds it to the members of its group. */
	if (group_index != ZC_OBJ_NONE) {
		zc_obj_section_at(ctx->obj, index)->group = group_index;
		group = zc_obj_section_at(ctx->obj, group_index);
		zc_buf_put_endian(&group->data, index, 4, ctx->target->big_endian);
		group->size = group->data.length;
	}

	/* Succeeded: the new section. */
	return index;
}
