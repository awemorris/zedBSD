/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The version script of a shared object: the one anonymous node
 *
 *	{ global: name; pattern*; local: *; };
 *
 * or any number of named ones, each with the nodes it inherits from
 *
 *	V1 { global: name; local: *; };
 *	V2 { global: other; } V1;
 *
 * that says which defined names the shared object exports.  A name that
 * matches a "global:" pattern is exported; a name that matches a "local:"
 * pattern is bound inside the shared object and left out of its dynamic
 * symbol table.  Spaces, C comments and "#" comments (to the end of the
 * line) between the words are ignored.  A name in double quotes is that name
 * and never a wildcard.  A pattern that is only "*" is tried after every
 * other pattern, as GNU ld and lld do.
 *
 * An extern "C" { ... } block holds patterns like any other.  The patterns
 * of an extern "C++" { ... } block are written for the names C++ shows to
 * the programmer; a name that is not mangled is its own such name and is
 * matched as it is, and a mangled one is an error, because this linker does
 * not turn a mangled name back.
 *
 * A name that a "global:" pattern of a named node matches has that node's
 * version.  The versions go into two tables the run-time loader reads:
 * .gnu.version, a 2-byte version index for each entry of .dynsym, and
 * .gnu.version_d, a record for each version.  Index 1 is the object itself,
 * and it is also the index of a name with no version; the nodes follow in
 * the order of the script.  A script with the anonymous node makes neither
 * table.
 *
 * Values referenced: the tables are those of the Linux Standard Base Core
 * Specification 5.0, "Symbol Versioning"; the script format is that of the tree's own
 * exports.map files (userland/desktop); the patterns are the shell
 * patterns of POSIX fnmatch with no flags.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fnmatch.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

/*
 * The version index of the object itself and of a name with no version, and the index of the first node.
 */
#define VERSION_GLOBAL		1U
#define VERSION_FIRST_NODE	2U

/*
 * The most nodes a script can have: an index has 15 bits.
 */
#define VERSION_NODES_MAX	0x7ffeU

/*
 * The most names a record of .gnu.version_d can have, the version's own and its parents': their number has 16 bits.
 */
#define VERDEF_NAMES_MAX	0xffffU

/*
 * The sizes of a record of .gnu.version_d and of the entry for one of its names, the same in every ELF form, and the version and the flag of a record.
 */
#define VERDEF_SIZE		20U
#define VERDAUX_SIZE		8U
#define VERDEF_CURRENT		1U
#define VERDEF_FLAG_BASE	1U

/*
 * What one token of the script is.
 */
enum token_kind {
	TOKEN_END,	/* the end of the text */
	TOKEN_LBRACE,
	TOKEN_RBRACE,
	TOKEN_SEMICOLON,
	TOKEN_COLON,
	TOKEN_WORD,	/* a name or a pattern */
	TOKEN_STRING,	/* "...": a name that is no pattern, or the language of an extern block */
	TOKEN_BAD	/* a character that starts no token, or a comment or a string that never ends */
};

/*
 * Where the reader is in the text.
 */
struct reader {
	const char *cursor;
	const char *end;		/* the NUL after the last byte of the file */
	unsigned long line;		/* 1-based line of the cursor */
	const char *path;		/* for diagnostics */
	struct zc_diag *diag;
	struct lk_version_script *script;	/* what is being read */
	char *pool;			/* the unused rest of the script's text */
};

/*
 * One token: its kind, and for a word or a string the start and the length in the text (without the quotes).
 */
struct token {
	enum token_kind kind;
	const char *start;
	size_t length;
	unsigned long line;
};

static int read_script(struct reader *reader);
static int read_node(struct reader *reader);
static int read_parents(struct reader *reader);
static int find_node(const struct lk_version_script *script, const char *name, size_t *found);
static int read_label(struct reader *reader, const struct token *word, int *local, unsigned *seen);
static int read_extern(struct reader *reader, int local);
static int expect_token(struct reader *reader, enum token_kind kind, const char *message);
static void reader_error(const struct reader *reader, unsigned long line, const char *message);
static void reader_name_error(const struct reader *reader, unsigned long line, const char *message, const char *name);
static void next_token(struct reader *reader, struct token *token);
static int token_is(const struct token *token, const char *text);
static int is_word_char(int letter);
static const char *copy_text(struct reader *reader, const struct token *token);
static void add_pattern(struct reader *reader, const struct token *token, int local, int cplusplus);
static int index_exact(const struct lk_version_script *script, struct zc_hash *exact, struct zc_diag *diag);
static void check_stars(const struct lk_version_script *script, struct zc_diag *diag);
static const struct lk_version_pattern *match_pattern(const struct lk_version_script *script, const struct zc_hash *exact, const char *name);
static const struct lk_version_pattern *match_wildcards(const struct lk_version_script *script, const char *name, enum lk_pattern_kind kind);
static int has_cplusplus(const struct lk_version_script *script);
static int is_mangled(const char *name);
static int check_defined_versions(const struct lk_ctx *ctx, const struct lk_version_script *script);
static const char *node_name(const struct lk_version_script *script, size_t node);
static void put_verdef(struct lk_ctx *ctx, struct zc_buf *table, size_t version, const char *name);
static void put_verdaux(struct lk_ctx *ctx, struct zc_buf *table, const char *name, size_t remaining);

/*
 * Reads the version script at path.
 */
int
lk_version_load(
	const char *path,
	struct lk_version_script *script,
	struct zc_diag *diag)
{
	struct zc_buf contents;
	struct reader reader;
	int status;

	/* The script starts empty so that it can be freed after a failure. */
	zc_vec_init(&script->nodes, sizeof(const char *));
	zc_vec_init(&script->parents, sizeof(struct lk_version_parent));
	zc_vec_init(&script->patterns, sizeof(struct lk_version_pattern));
	script->text = NULL;

	/* The whole file, ended by a NUL so that the reader needs no length. */
	zc_buf_init(&contents);
	status = zc_file_read(path, &contents);
	if (status != 0) {
		zc_error(diag, NULL, "cannot read the version script `%s'", path);
		zc_buf_free(&contents);
		return -1;
	}
	zc_buf_putc(&contents, 0);

	/* The names are copied here, each ended by a NUL; they cannot take more room than the text, where something stands between any two. */
	script->text = zc_xmalloc(contents.length + 1U);
	reader.cursor = (const char *)contents.data;
	reader.end = reader.cursor + contents.length - 1U;
	reader.line = 1;
	reader.path = path;
	reader.diag = diag;
	reader.script = script;
	reader.pool = script->text;

	/* Reads it all; the file's bytes are no longer needed then, because the names were copied. */
	status = read_script(&reader);
	zc_buf_free(&contents);
	if (status != 0)
		return -1;

	/* Succeeded: the script holds its nodes and patterns. */
	return 0;
}

/*
 * Sets version_local on each defined global the script makes local, and version on each one a named node exports.
 */
int
lk_version_apply(
	struct lk_ctx *ctx,
	const struct lk_version_script *script)
{
	const struct lk_version_pattern *pattern;
	struct lk_symbol *symbol;
	struct zc_hash exact;
	size_t index;
	int cplusplus;
	int named;
	int status;

	/* The names written out in full are looked up in a table. */
	zc_hash_init(&exact);
	status = index_exact(script, &exact, ctx->diag);
	if (status != 0) {
		zc_hash_free(&exact);
		return -1;
	}

	/* A lone "*" in two nodes is worth a warning. */
	check_stars(script, ctx->diag);

	/* Only named nodes are versions; the tables of the output come from them. */
	named = 0;
	if (script->nodes.count != 0 && node_name(script, 0) != NULL) {
		named = 1;
		ctx->versions = script;
	}

	/* Each definition other modules could see is checked against the patterns. */
	cplusplus = has_cplusplus(script);
	for (index = 0; index < ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);
		if (symbol->state != LK_SYM_DEFINED && symbol->state != LK_SYM_COMMON)
			continue;
		if (symbol->visibility != ZC_STV_DEFAULT && symbol->visibility != ZC_STV_PROTECTED)
			continue;
		pattern = match_pattern(script, &exact, symbol->name);

		/* A C++ pattern could mean a mangled name that nothing else writes out, and there is no telling. */
		if (cplusplus != 0 && is_mangled(symbol->name) != 0 && (pattern == NULL || pattern->kind != LK_PATTERN_NAME)) {
			zc_error(ctx->diag, NULL, "cannot tell whether an extern \"C++\" pattern of the version script names `%s': mangled names are not read", symbol->name);
			zc_hash_free(&exact);
			return -1;
		}

		/* A name no pattern matches stays exported, with no version. */
		if (pattern == NULL)
			continue;
		if (pattern->local != 0)
			symbol->version_local = 1;
		else if (named != 0)
			symbol->version = (uint16_t)(pattern->node + VERSION_FIRST_NODE);
	}
	zc_hash_free(&exact);

	/* Under --no-undefined-version, every explicit global name in the script must be defined. */
	if (ctx->options->no_undefined_version != 0) {
		status = check_defined_versions(ctx, script);
		if (status != 0)
			return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Makes .gnu.version and .gnu.version_d, and adds the versions' names to .dynstr.
 */
void
lk_version_make_tables(
	struct lk_ctx *ctx)
{
	struct lk_output_section *section;
	const struct lk_symbol *symbol;
	const char *name;
	size_t index;
	uint16_t version;

	/* The index of each symbol's version, the null symbol's being 0; an import has none, because the libraries' versions are not read. */
	section = lk_output_section_get(ctx, ".gnu.version", ZC_SHT_GNU_VERSYM, ZC_SHF_ALLOC, LK_RANK_VERSYM);
	section->align = 2;
	section->entry_size = 2;
	section->synthetic = 1;
	zc_buf_put_endian(&section->contents, 0, 2, ctx->target->big_endian);
	for (index = 1; index < ctx->dynsyms.count; index++) {
		symbol = *(const struct lk_symbol **)zc_vec_at(&ctx->dynsyms, index);
		version = symbol->version;
		if (version == 0)
			version = VERSION_GLOBAL;
		zc_buf_put_endian(&section->contents, version, 2, ctx->target->big_endian);
	}
	section->size = section->contents.length;

	/* The object's own record, by the name other objects need it under, then one for each node. */
	section = lk_output_section_get(ctx, ".gnu.version_d", ZC_SHT_GNU_VERDEF, ZC_SHF_ALLOC, LK_RANK_VERDEF);
	section->align = 4;
	section->synthetic = 1;
	name = ctx->options->soname;
	if (name == NULL)
		name = zc_path_basename(ctx->options->output);
	put_verdef(ctx, &section->contents, VERSION_GLOBAL, name);
	for (index = 0; index < ctx->versions->nodes.count; index++) {
		name = node_name(ctx->versions, index);
		put_verdef(ctx, &section->contents, index + VERSION_FIRST_NODE, name);
	}
	section->size = section->contents.length;

	/* The string table grew. */
	ctx->s_dynstr->size = ctx->s_dynstr->contents.length;
}

/*
 * Returns the number of versions .gnu.version_d defines, the object's own included.
 */
uint32_t
lk_version_count(
	const struct lk_ctx *ctx)
{
	/* One for each node and one for the object. */
	return (uint32_t)ctx->versions->nodes.count + 1U;
}

/*
 * Frees what lk_version_load made.
 */
void
lk_version_free(
	struct lk_version_script *script)
{
	/* The nodes, the patterns and the text they point into. */
	zc_vec_free(&script->nodes);
	zc_vec_free(&script->parents);
	zc_vec_free(&script->patterns);
	free(script->text);
	script->text = NULL;
}

/* Reads the nodes of the script, each with the semicolon after it: 0, or -1 after a diagnostic. */
static int
read_script(
	struct reader *reader)
{
	struct lk_version_script *script;
	struct token token;
	const char **slot;
	const char *name;
	size_t found;
	int named;
	int status;

	/* The first node says whether the nodes have names. */
	script = reader->script;
	next_token(reader, &token);
	named = 1;
	if (token.kind == TOKEN_LBRACE)
		named = 0;

	/* One node after another, up to the end of the file; there is at least one. */
	do {
		/* The name of a node comes before its brace; the anonymous node starts with it. */
		name = NULL;
		if (token.kind == TOKEN_WORD || token.kind == TOKEN_STRING) {
			name = copy_text(reader, &token);
			if (find_node(script, name, &found) != 0) {
				reader_name_error(reader, token.line, "the version script has a second node named", name);
				return -1;
			}
			status = expect_token(reader, TOKEN_LBRACE, "expected `{' after the name of a version node");
			if (status != 0)
				return -1;
		} else if (token.kind != TOKEN_LBRACE) {
			if (token.kind != TOKEN_BAD)
				reader_error(reader, token.line, "expected `{' or the name of a node in the version script");
			return -1;
		}

		/* The anonymous node stands alone. */
		if (script->nodes.count != 0 && (named == 0 || name == NULL)) {
			reader_error(reader, token.line, "a version node without a name cannot stand with another node");
			return -1;
		}
		if (script->nodes.count == VERSION_NODES_MAX) {
			reader_error(reader, token.line, "too many nodes in the version script");
			return -1;
		}
		slot = zc_vec_push(&script->nodes);
		*slot = name;

		/* What it holds, and what follows its closing brace. */
		status = read_node(reader);
		if (status != 0)
			return -1;
		if (named != 0)
			status = read_parents(reader);
		else
			status = expect_token(reader, TOKEN_SEMICOLON, "expected `;' after `}' in the version script");
		if (status != 0)
			return -1;
		next_token(reader, &token);
	} while (token.kind != TOKEN_END);

	/* Succeeded: the whole script was read. */
	return 0;
}

/* Reads the names of the nodes the last node inherits from, after its closing brace, and the semicolon: 0, or -1 after a diagnostic. */
static int
read_parents(
	struct reader *reader)
{
	struct lk_version_parent *entry;
	struct token token;
	const char *name;
	size_t parent;
	size_t names;

	/* Each name is that of an earlier node; the last node itself is not one. */
	names = 1;
	for (;;) {
		next_token(reader, &token);
		if (token.kind != TOKEN_WORD && token.kind != TOKEN_STRING)
			break;
		name = copy_text(reader, &token);
		if (find_node(reader->script, name, &parent) == 0 || parent == reader->script->nodes.count - 1U) {
			reader_name_error(reader, token.line, "the version script has no earlier node named", name);
			return -1;
		}
		if (names == VERDEF_NAMES_MAX) {
			reader_error(reader, token.line, "a node of the version script inherits from too many nodes");
			return -1;
		}
		names++;
		entry = zc_vec_push(&reader->script->parents);
		entry->node = reader->script->nodes.count - 1U;
		entry->parent = parent;
	}

	/* The semicolon that ends the node. */
	if (token.kind != TOKEN_SEMICOLON) {
		if (token.kind != TOKEN_BAD)
			reader_error(reader, token.line, "expected `;' or the name of a node after `}' in the version script");
		return -1;
	}

	/* Succeeded: the node ended. */
	return 0;
}

/* Looks for the node of a name: 1 with its index in *found, or 0. */
static int
find_node(
	const struct lk_version_script *script,
	const char *name,
	size_t *found)
{
	const char *existing;
	size_t index;

	/* The anonymous node has no name to find. */
	for (index = 0; index < script->nodes.count; index++) {
		existing = node_name(script, index);
		if (existing == NULL || strcmp(existing, name) != 0)
			continue;
		*found = index;
		return 1;
	}

	/* No node has it. */
	return 0;
}

/* Reads a node after its opening brace, the closing brace included: 0, or -1 after a diagnostic. */
static int
read_node(
	struct reader *reader)
{
	struct token token;
	struct token follower;
	unsigned seen;
	int local;
	int status;

	/* The patterns before any label are global. */
	local = 0;
	seen = 0;
	for (;;) {
		/* The closing brace ends the node, and anything else but a word or a string is wrong here. */
		next_token(reader, &token);
		if (token.kind == TOKEN_RBRACE)
			break;
		if (token.kind != TOKEN_WORD && token.kind != TOKEN_STRING) {
			if (token.kind != TOKEN_BAD)
				reader_error(reader, token.line, "expected a pattern or `}' in the version script");
			return -1;
		}

		/* The word extern starts a block of patterns of one language. */
		if (token.kind == TOKEN_WORD && token_is(&token, "extern") != 0) {
			status = read_extern(reader, local);
			if (status != 0)
				return -1;
			continue;
		}

		/* A word is a label when a colon follows, and a pattern when a semicolon does. */
		next_token(reader, &follower);
		if (follower.kind == TOKEN_COLON && token.kind == TOKEN_WORD) {
			status = read_label(reader, &token, &local, &seen);
			if (status != 0)
				return -1;
			continue;
		}
		if (follower.kind != TOKEN_SEMICOLON) {
			if (follower.kind != TOKEN_BAD)
				reader_error(reader, follower.line, "expected `;' after a pattern in the version script");
			return -1;
		}
		add_pattern(reader, &token, local, 0);
	}

	/* Succeeded: the node was read. */
	return 0;
}

/* Takes a label of a node: sets *local for the patterns that follow it, and *seen (1 global, 2 local) to refuse a second one.  0, or -1 after a diagnostic. */
static int
read_label(
	struct reader *reader,
	const struct token *word,
	int *local,
	unsigned *seen)
{
	/* The patterns to export; each label may come once. */
	if (token_is(word, "global") != 0) {
		if ((*seen & 1U) != 0) {
			reader_error(reader, word->line, "`global:' appears twice in the version script");
			return -1;
		}
		*seen |= 1U;
		*local = 0;
		return 0;
	}

	/* The patterns to keep inside. */
	if (token_is(word, "local") != 0) {
		if ((*seen & 2U) != 0) {
			reader_error(reader, word->line, "`local:' appears twice in the version script");
			return -1;
		}
		*seen |= 2U;
		*local = 1;
		return 0;
	}

	/* There is no other label. */
	reader_error(reader, word->line, "only `global:' and `local:' are labels of a version script");
	return -1;
}

/* Reads a block of patterns after the word extern, the semicolon after its brace included: 0, or -1 after a diagnostic. */
static int
read_extern(
	struct reader *reader,
	int local)
{
	struct token token;
	int cplusplus;
	int status;

	/* The language is a string, C or C++. */
	next_token(reader, &token);
	if (token.kind != TOKEN_STRING) {
		if (token.kind != TOKEN_BAD)
			reader_error(reader, token.line, "expected a language in double quotes after `extern' in the version script");
		return -1;
	}
	cplusplus = token_is(&token, "C++");
	if (cplusplus == 0 && token_is(&token, "C") == 0) {
		reader_error(reader, token.line, "the language of an extern block in the version script is neither \"C\" nor \"C++\"");
		return -1;
	}
	status = expect_token(reader, TOKEN_LBRACE, "expected `{' after the language of an extern block in the version script");
	if (status != 0)
		return -1;

	/* The patterns; the last one may go without its semicolon. */
	next_token(reader, &token);
	while (token.kind == TOKEN_WORD || token.kind == TOKEN_STRING) {
		add_pattern(reader, &token, local, cplusplus);
		next_token(reader, &token);
		if (token.kind != TOKEN_SEMICOLON)
			break;
		next_token(reader, &token);
	}
	if (token.kind != TOKEN_RBRACE) {
		if (token.kind != TOKEN_BAD)
			reader_error(reader, token.line, "expected `;' or `}' in an extern block of the version script");
		return -1;
	}

	/* The block ends like a pattern. */
	status = expect_token(reader, TOKEN_SEMICOLON, "expected `;' after an extern block in the version script");
	if (status != 0)
		return -1;

	/* Succeeded: the block was read. */
	return 0;
}

/* Reads one token that must be of a kind: 0, or -1 after a diagnostic with the message. */
static int
expect_token(
	struct reader *reader,
	enum token_kind kind,
	const char *message)
{
	struct token token;

	/* A bad token has had its diagnostic. */
	next_token(reader, &token);
	if (token.kind != kind) {
		if (token.kind != TOKEN_BAD)
			reader_error(reader, token.line, message);
		return -1;
	}

	/* Succeeded: the token was there. */
	return 0;
}

/* Writes one error with the script's path and a line. */
static void
reader_error(
	const struct reader *reader,
	unsigned long line,
	const char *message)
{
	struct zc_loc loc;

	/* The place is the file and the line; the column is not tracked. */
	loc.file = reader->path;
	loc.line = line;
	loc.column = 0;
	zc_error(reader->diag, &loc, "%s", message);
}

/* Writes one error with the script's path and a line, the message followed by a name. */
static void
reader_name_error(
	const struct reader *reader,
	unsigned long line,
	const char *message,
	const char *name)
{
	struct zc_loc loc;

	/* The place is the file and the line; the column is not tracked. */
	loc.file = reader->path;
	loc.line = line;
	loc.column = 0;
	zc_error(reader->diag, &loc, "%s `%s'", message, name);
}

/* Reads the next token, skipping spaces and comments; a bad character or an unfinished comment or string is TOKEN_BAD after its diagnostic. */
static void
next_token(
	struct reader *reader,
	struct token *token)
{
	const char *cursor;

	/* Skips what separates tokens: spaces, newlines and comments. */
	cursor = reader->cursor;
	for (;;) {
		if (*cursor == '\n') {
			reader->line++;
			cursor++;
		} else if (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\f' || *cursor == '\v') {
			cursor++;
		} else if (cursor[0] == '/' && cursor[1] == '*') {
			token->line = reader->line;
			cursor += 2;
			while (*cursor != '\0' && (cursor[0] != '*' || cursor[1] != '/')) {
				if (*cursor == '\n')
					reader->line++;
				cursor++;
			}
			if (*cursor == '\0') {
				reader->cursor = cursor;
				token->kind = TOKEN_BAD;
				token->start = cursor;
				token->length = 0;
				reader_error(reader, token->line, "unterminated comment in the version script");
				return;
			}
			cursor += 2;
		} else if (*cursor == '#') {
			/* A comment that runs to the end of the line, which the newline ends and is read as one. */
			while (*cursor != '\0' && *cursor != '\n')
				cursor++;
		} else {
			break;
		}
	}

	/* The token starts here. */
	token->line = reader->line;
	token->start = cursor;
	token->length = 0;
	if (*cursor == '\0' && cursor != reader->end) {
		token->kind = TOKEN_BAD;
		reader_error(reader, token->line, "a NUL character in the version script");
	} else if (*cursor == '\0') {
		token->kind = TOKEN_END;
	} else if (*cursor == '{') {
		token->kind = TOKEN_LBRACE;
		cursor++;
	} else if (*cursor == '}') {
		token->kind = TOKEN_RBRACE;
		cursor++;
	} else if (*cursor == ';') {
		token->kind = TOKEN_SEMICOLON;
		cursor++;
	} else if (*cursor == ':') {
		token->kind = TOKEN_COLON;
		cursor++;
	} else if (*cursor == '"') {
		/* The text between the quotes; it stays on one line. */
		token->kind = TOKEN_STRING;
		cursor++;
		token->start = cursor;
		while (*cursor != '\0' && *cursor != '"' && *cursor != '\n')
			cursor++;
		token->length = (size_t)(cursor - token->start);
		if (*cursor == '"') {
			cursor++;
		} else {
			token->kind = TOKEN_BAD;
			reader_error(reader, token->line, "unterminated string in the version script");
		}
	} else if (is_word_char((unsigned char)*cursor) != 0) {
		/* Two colons inside a word belong to a C++ name; one ends a label. */
		token->kind = TOKEN_WORD;
		while (is_word_char((unsigned char)*cursor) != 0 || (cursor[0] == ':' && cursor[1] == ':')) {
			if (*cursor == ':')
				cursor++;
			cursor++;
		}
		token->length = (size_t)(cursor - token->start);
	} else {
		token->kind = TOKEN_BAD;
		reader_error(reader, token->line, "unexpected character in the version script");
		cursor++;
	}
	reader->cursor = cursor;
}

/* Tells whether a token is a word or a string of exactly this text: 1 or 0. */
static int
token_is(
	const struct token *token,
	const char *text)
{
	size_t length;

	/* The length, then the bytes. */
	length = strlen(text);
	if (token->length != length)
		return 0;
	if (memcmp(token->start, text, length) != 0)
		return 0;

	/* The same text. */
	return 1;
}

/* Tells whether a letter can be in a name or a pattern: 1 or 0. */
static int
is_word_char(
	int letter)
{
	/* Letters, digits and the characters of C names. */
	if ((letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z') || (letter >= '0' && letter <= '9'))
		return 1;
	if (letter == '_' || letter == '.' || letter == '$')
		return 1;

	/* The pattern characters: * ? [ ] and, inside brackets, - and !; a C++ destructor's name has a ~. */
	if (letter == '*' || letter == '?' || letter == '[' || letter == ']' || letter == '-' || letter == '!' || letter == '~')
		return 1;

	/* Any other character ends the word. */
	return 0;
}

/* Copies a token's text into the pool, ended by a NUL, and returns the copy. */
static const char *
copy_text(
	struct reader *reader,
	const struct token *token)
{
	char *copy;

	/* The pool has room for every name of the script. */
	copy = reader->pool;
	memcpy(copy, token->start, token->length);
	copy[token->length] = '\0';
	reader->pool = copy + token->length + 1U;

	/* The copy. */
	return copy;
}

/* Adds a pattern to the last node of the script. */
static void
add_pattern(
	struct reader *reader,
	const struct token *token,
	int local,
	int cplusplus)
{
	struct lk_version_pattern *pattern;

	/* Where it is and what it says. */
	pattern = zc_vec_push(&reader->script->patterns);
	pattern->text = copy_text(reader, token);
	pattern->node = reader->script->nodes.count - 1U;
	pattern->local = local;
	pattern->cplusplus = cplusplus;

	/* The characters * ? and [ start a wildcard, except in double quotes. */
	pattern->kind = LK_PATTERN_NAME;
	if (token->kind == TOKEN_WORD && strcmp(pattern->text, "*") == 0)
		pattern->kind = LK_PATTERN_STAR;
	else if (token->kind == TOKEN_WORD && strpbrk(pattern->text, "*?[") != NULL)
		pattern->kind = LK_PATTERN_WILDCARD;
}

/* Puts each name written out in full into the table with its pattern: 0, or -1 after a diagnostic when one node makes one both global and local. */
static int
index_exact(
	const struct lk_version_script *script,
	struct zc_hash *exact,
	struct zc_diag *diag)
{
	struct lk_version_pattern *pattern;
	const struct lk_version_pattern *first;
	size_t length;
	size_t index;

	/* The wildcards are left out. */
	for (index = 0; index < script->patterns.count; index++) {
		pattern = zc_vec_at(&script->patterns, index);
		if (pattern->kind != LK_PATTERN_NAME)
			continue;

		/* The first pattern of a name stays. */
		length = strlen(pattern->text);
		first = zc_hash_get(exact, pattern->text, length);
		if (first == NULL) {
			zc_hash_put(exact, pattern->text, length, pattern);
			continue;
		}

		/* The same name on both sides of a node is a contradiction. */
		if (first->node == pattern->node) {
			if (first->local != pattern->local) {
				zc_error(diag, NULL, "the version script makes `%s' both global and local", pattern->text);
				return -1;
			}
			continue;
		}

		/* A name can have one version; two nodes that both keep it inside agree. */
		if (first->local == 0 || pattern->local == 0)
			zc_warning(diag, NULL, "the version script has `%s' in the nodes `%s' and `%s'; the first is used", pattern->text, node_name(script, first->node), node_name(script, pattern->node));
	}

	/* Succeeded: the names are in the table. */
	return 0;
}

/* Warns when two nodes have the lone "*" and do not agree on what it does. */
static void
check_stars(
	const struct lk_version_script *script,
	struct zc_diag *diag)
{
	const struct lk_version_pattern *pattern;
	const struct lk_version_pattern *last;
	size_t index;

	/* Compares each lone "*" with the one before it. */
	last = NULL;
	for (index = 0; index < script->patterns.count; index++) {
		pattern = zc_vec_at(&script->patterns, index);
		if (pattern->kind != LK_PATTERN_STAR)
			continue;
		if (last != NULL && last->node != pattern->node && (last->local == 0 || pattern->local == 0))
			zc_warning(diag, NULL, "the version script has `*' in the nodes `%s' and `%s'; the last is used", node_name(script, last->node), node_name(script, pattern->node));
		last = pattern;
	}
}

/*
 * Returns the pattern that decides a name, or NULL when no pattern matches it.  The name written out comes first,
 * then the wildcards, then the lone "*".  Of the nodes with a wildcard that matches, the last one decides, and in it
 * a global wildcard comes before a local one.
 *
 * Procedure referenced: GNU ld and lld try a pattern that is only "*" after every other pattern, so that
 * "{ global: *; local: foo_*; };" keeps foo_a local; and both let the wildcards of a later node win.
 */
static const struct lk_version_pattern *
match_pattern(
	const struct lk_version_script *script,
	const struct zc_hash *exact,
	const char *name)
{
	const struct lk_version_pattern *pattern;

	/* The name is written out. */
	pattern = zc_hash_get(exact, name, strlen(name));
	if (pattern != NULL)
		return pattern;

	/* A wildcard matches. */
	pattern = match_wildcards(script, name, LK_PATTERN_WILDCARD);
	if (pattern != NULL)
		return pattern;

	/* The lone "*", if there is one. */
	pattern = match_wildcards(script, name, LK_PATTERN_STAR);
	return pattern;
}

/* Returns the wildcard that decides a name, of the lone "*" patterns or of the others as the kind says, or NULL when none matches. */
static const struct lk_version_pattern *
match_wildcards(
	const struct lk_version_script *script,
	const char *name,
	enum lk_pattern_kind kind)
{
	const struct lk_version_pattern *pattern;
	const struct lk_version_pattern *found;
	size_t index;

	/* From the last node back: a global pattern decides at once, and a local one waits for a global one of its node. */
	found = NULL;
	for (index = script->patterns.count; index > 0; index--) {
		pattern = zc_vec_at(&script->patterns, index - 1U);
		if (found != NULL && found->node != pattern->node)
			break;
		if (pattern->kind != kind)
			continue;
		if (kind == LK_PATTERN_WILDCARD && fnmatch(pattern->text, name, 0) != 0)
			continue;
		if (pattern->local == 0)
			return pattern;
		found = pattern;
	}

	/* The local pattern, or none. */
	return found;
}

/* Tells whether the script has an extern "C++" pattern that a mangled name could be meant by: 1 or 0. */
static int
has_cplusplus(
	const struct lk_version_script *script)
{
	const struct lk_version_pattern *pattern;
	size_t index;

	/* The lone "*" is every name, however it is written. */
	for (index = 0; index < script->patterns.count; index++) {
		pattern = zc_vec_at(&script->patterns, index);
		if (pattern->cplusplus != 0 && pattern->kind != LK_PATTERN_STAR)
			return 1;
	}

	/* None. */
	return 0;
}

/* Tells whether a name is a mangled C++ name: 1 or 0. */
static int
is_mangled(
	const char *name)
{
	/* Values referenced: the Itanium C++ ABI, 5.1.2 "General Structure": a mangled name starts with _Z. */
	if (name[0] == '_' && name[1] == 'Z')
		return 1;

	/* A name as the source has it. */
	return 0;
}

/* Tells whether every explicit global name in the script is defined: 0, or -1 after diagnostics. */
static int
check_defined_versions(
	const struct lk_ctx *ctx,
	const struct lk_version_script *script)
{
	const struct lk_version_pattern *pattern;
	const struct lk_symbol *symbol;
	const char *version;
	unsigned long errors_before;
	size_t index;

	/* Checks each non-wildcard global entry in script order. */
	errors_before = ctx->diag->error_count;
	for (index = 0; index < script->patterns.count; index++) {
		pattern = zc_vec_at(&script->patterns, index);
		if (pattern->local != 0 || pattern->kind != LK_PATTERN_NAME)
			continue;
		symbol = lk_symbol_lookup(ctx, pattern->text);
		if (symbol != NULL &&
		    (symbol->state == LK_SYM_DEFINED ||
		     symbol->state == LK_SYM_COMMON ||
		     symbol->state == LK_SYM_SYNTHETIC))
			continue;
		version = node_name(script, pattern->node);
		if (version == NULL)
			version = "global";
		zc_error(ctx->diag, NULL, "version script assignment of '%s' to symbol '%s' failed: symbol not defined", version, pattern->text);
	}

	/* Reports whether any explicit global name lacked a definition. */
	if (ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: every explicit global name is defined. */
	return 0;
}

/* Returns the name of a node, or NULL for the anonymous one. */
static const char *
node_name(
	const struct lk_version_script *script,
	size_t node)
{
	/* The list has the names in the order of the file. */
	return *(const char **)zc_vec_at(&script->nodes, node);
}

/* Appends the record of a version, its name and the names of the nodes it inherits from; the last version's record is the last. */
static void
put_verdef(
	struct lk_ctx *ctx,
	struct zc_buf *table,
	size_t version,
	const char *name)
{
	const struct lk_version_parent *parent;
	size_t names;
	size_t index;
	uint32_t next;
	unsigned flags;
	int big_endian;

	/* The version's own name, then one for each parent. */
	names = 1;
	for (index = 0; index < ctx->versions->parents.count; index++) {
		parent = zc_vec_at(&ctx->versions->parents, index);
		if (parent->node + VERSION_FIRST_NODE == version)
			names++;
	}

	/* The distance to the next record, 0 in the last. */
	next = 0;
	if (version != lk_version_count(ctx))
		next = VERDEF_SIZE + (uint32_t)names * VERDAUX_SIZE;
	flags = 0;
	if (version == VERSION_GLOBAL)
		flags = VERDEF_FLAG_BASE;

	/* The record: its form's version, the flags, the index, the number of names, the hash of its own name, where its names are, and the distance. */
	big_endian = ctx->target->big_endian;
	zc_buf_put_endian(table, VERDEF_CURRENT, 2, big_endian);
	zc_buf_put_endian(table, flags, 2, big_endian);
	zc_buf_put_endian(table, version, 2, big_endian);
	zc_buf_put_endian(table, names, 2, big_endian);
	zc_buf_put_endian(table, lk_sysv_hash(name), 4, big_endian);
	zc_buf_put_endian(table, VERDEF_SIZE, 4, big_endian);
	zc_buf_put_endian(table, next, 4, big_endian);

	/* The names, with the number of those that follow each. */
	names--;
	put_verdaux(ctx, table, name, names);
	for (index = 0; index < ctx->versions->parents.count; index++) {
		parent = zc_vec_at(&ctx->versions->parents, index);
		if (parent->node + VERSION_FIRST_NODE != version)
			continue;
		names--;
		put_verdaux(ctx, table, node_name(ctx->versions, parent->parent), names);
	}
}

/* Appends the entry of one name of a version's record: its offset in .dynstr, where it is added, and the distance to the next entry, 0 when none remains. */
static void
put_verdaux(
	struct lk_ctx *ctx,
	struct zc_buf *table,
	const char *name,
	size_t remaining)
{
	uint32_t next;

	/* The entries of a record stand one after another. */
	next = 0;
	if (remaining != 0)
		next = VERDAUX_SIZE;
	zc_buf_put_endian(table, lk_dynstr_add(&ctx->s_dynstr->contents, name), 4, ctx->target->big_endian);
	zc_buf_put_endian(table, next, 4, ctx->target->big_endian);
}
