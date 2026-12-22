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
 * that says which defined names the shared object exports.  A name that
 * matches a "global:" pattern is exported; a name that matches a "local:"
 * pattern is bound inside the shared object and left out of its dynamic
 * symbol table.  Spaces, C comments and "#" comments (to the end of the
 * line) between the words are ignored.  A pattern that is only "*" is tried
 * after every other pattern, as GNU ld and lld do.
 *
 * Values referenced: the script format is that of the tree's own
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
 * What one token of the script is.
 */
enum token_kind {
	TOKEN_END,	/* the end of the text */
	TOKEN_LBRACE,
	TOKEN_RBRACE,
	TOKEN_SEMICOLON,
	TOKEN_COLON,
	TOKEN_WORD,	/* a name or a pattern */
	TOKEN_STRING,	/* "..." (only extern "C++" has one, and it is refused) */
	TOKEN_BAD	/* a character that starts no token, or a comment that never ends */
};

/*
 * Where the reader is in the text.
 */
struct reader {
	const char *cursor;
	unsigned long line;		/* 1-based line of the cursor */
	const char *path;		/* for diagnostics */
	struct zc_diag *diag;
};

/*
 * One token: its kind, and for a word the start and the length in the text.
 */
struct token {
	enum token_kind kind;
	const char *start;
	size_t length;
	unsigned long line;
};

static void reader_error(const struct reader *reader, unsigned long line, const char *message);
static void next_token(struct reader *reader, struct token *token);
static int is_word_char(int letter);
static int add_pattern(struct zc_vec *list, char **pool, const struct token *word);
static int is_glob(const char *pattern);
static int has_exact(const struct zc_vec *list, const char *name);
static int has_glob_match(const struct zc_vec *list, const char *name);
static int has_star(const struct zc_vec *list);
static int symbol_is_local(const struct lk_version_script *script, const char *name);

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
	struct token token;
	struct token word;
	struct zc_vec *list;
	char *pool;
	int seen_global;
	int seen_local;
	int status;
	int failed;

	/* The script starts empty so that it can be freed after a failure. */
	zc_vec_init(&script->global_patterns, sizeof(const char *));
	zc_vec_init(&script->local_patterns, sizeof(const char *));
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

	/* The patterns are copied here, each ended by a NUL; they cannot take more room than the text. */
	script->text = zc_xmalloc(contents.length + 1U);
	pool = script->text;
	reader.cursor = (const char *)contents.data;
	reader.line = 1;
	reader.path = path;
	reader.diag = diag;
	failed = 0;

	/* The node opens with a brace; a name before it is a named version node, which this linker does not have. */
	next_token(&reader, &token);
	if (token.kind == TOKEN_WORD) {
		if (token.length == 6U && strncmp(token.start, "extern", 6) == 0)
			reader_error(&reader, token.line, "extern blocks in a version script are not supported");
		else
			reader_error(&reader, token.line, "named version nodes are not supported");
		failed = 1;
	} else if (token.kind != TOKEN_LBRACE) {
		if (token.kind != TOKEN_BAD)
			reader_error(&reader, token.line, "expected `{' at the start of the version script");
		failed = 1;
	}

	/* The patterns before any label are global; each label may come once. */
	list = &script->global_patterns;
	seen_global = 0;
	seen_local = 0;
	while (failed == 0) {
		next_token(&reader, &token);

		/* The closing brace ends the node. */
		if (token.kind == TOKEN_RBRACE)
			break;

		/* A name in double quotes is not read, and anything else but a word is wrong here. */
		if (token.kind == TOKEN_STRING) {
			reader_error(&reader, token.line, "names in double quotes in a version script are not supported");
			failed = 1;
			break;
		}
		if (token.kind != TOKEN_WORD) {
			if (token.kind != TOKEN_BAD)
				reader_error(&reader, token.line, "expected a pattern or `}' in the version script");
			failed = 1;
			break;
		}

		/* An extern block is refused. */
		if (token.length == 6U && strncmp(token.start, "extern", 6) == 0) {
			reader_error(&reader, token.line, "extern blocks in a version script are not supported");
			failed = 1;
			break;
		}

		/* A word is a label when a colon follows, and a pattern when a semicolon does. */
		word = token;
		next_token(&reader, &token);
		if (token.kind == TOKEN_COLON) {
			if (word.length == 6U && strncmp(word.start, "global", 6) == 0) {
				if (seen_global != 0) {
					reader_error(&reader, word.line, "`global:' appears twice in the version script");
					failed = 1;
					break;
				}
				seen_global = 1;
				list = &script->global_patterns;
			} else if (word.length == 5U && strncmp(word.start, "local", 5) == 0) {
				if (seen_local != 0) {
					reader_error(&reader, word.line, "`local:' appears twice in the version script");
					failed = 1;
					break;
				}
				seen_local = 1;
				list = &script->local_patterns;
			} else {
				reader_error(&reader, word.line, "only `global:' and `local:' are labels of a version script");
				failed = 1;
				break;
			}
			continue;
		}
		if (token.kind != TOKEN_SEMICOLON) {
			if (token.kind == TOKEN_STRING)
				reader_error(&reader, token.line, "extern blocks in a version script are not supported");
			else if (token.kind != TOKEN_BAD)
				reader_error(&reader, token.line, "expected `;' after a pattern in the version script");
			failed = 1;
			break;
		}
		if (add_pattern(list, &pool, &word) != 0) {
			failed = 1;
			break;
		}
	}

	/* A semicolon follows the closing brace and nothing follows it. */
	if (failed == 0) {
		next_token(&reader, &token);
		if (token.kind != TOKEN_SEMICOLON) {
			if (token.kind != TOKEN_BAD)
				reader_error(&reader, token.line, "expected `;' after `}' in the version script");
			failed = 1;
		}
	}
	if (failed == 0) {
		next_token(&reader, &token);
		if (token.kind != TOKEN_END) {
			if (token.kind != TOKEN_BAD)
				reader_error(&reader, token.line, "more than one version node is not supported");
			failed = 1;
		}
	}

	/* The file's bytes are no longer needed: the patterns were copied. */
	zc_buf_free(&contents);
	if (failed != 0)
		return -1;

	/* Succeeded: the script holds its patterns. */
	return 0;
}

/*
 * Sets version_local on each defined global the script makes local.
 */
int
lk_version_apply(
	struct lk_ctx *ctx,
	const struct lk_version_script *script)
{
	struct lk_symbol *symbol;
	const char *pattern;
	size_t index;

	/* A name that is both global and local with no pattern character is a contradiction. */
	for (index = 0; index < script->global_patterns.count; index++) {
		pattern = *(const char **)zc_vec_at(&script->global_patterns, index);
		if (is_glob(pattern) != 0)
			continue;
		if (has_exact(&script->local_patterns, pattern) == 0)
			continue;
		zc_error(ctx->diag, NULL, "the version script makes `%s' both global and local", pattern);
		return -1;
	}

	/* Each definition other modules could see is checked against the patterns. */
	for (index = 0; index < ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);
		if (symbol->state != LK_SYM_DEFINED && symbol->state != LK_SYM_COMMON)
			continue;
		if (symbol->visibility != ZC_STV_DEFAULT && symbol->visibility != ZC_STV_PROTECTED)
			continue;
		if (symbol_is_local(script, symbol->name) != 0)
			symbol->version_local = 1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Frees what lk_version_load made.
 */
void
lk_version_free(
	struct lk_version_script *script)
{
	/* The pattern lists and the text they point into. */
	zc_vec_free(&script->global_patterns);
	zc_vec_free(&script->local_patterns);
	free(script->text);
	script->text = NULL;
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

/* Reads the next token, skipping spaces and comments; a bad character or an unfinished comment is TOKEN_BAD after its diagnostic. */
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
	if (*cursor == '\0') {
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
		token->kind = TOKEN_STRING;
		cursor++;
		while (*cursor != '\0' && *cursor != '"' && *cursor != '\n')
			cursor++;
		if (*cursor == '"')
			cursor++;
	} else if (is_word_char((unsigned char)*cursor) != 0) {
		token->kind = TOKEN_WORD;
		while (is_word_char((unsigned char)*cursor) != 0)
			cursor++;
		token->length = (size_t)(cursor - token->start);
	} else {
		token->kind = TOKEN_BAD;
		reader_error(reader, token->line, "unexpected character in the version script");
		cursor++;
	}
	reader->cursor = cursor;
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

	/* The pattern characters: * ? [ ] and, inside brackets, - and !. */
	if (letter == '*' || letter == '?' || letter == '[' || letter == ']' || letter == '-' || letter == '!')
		return 1;

	/* Any other character ends the word. */
	return 0;
}

/* Copies a pattern into the pool and adds it to a list: 0. */
static int
add_pattern(
	struct zc_vec *list,
	char **pool,
	const struct token *word)
{
	const char **slot;
	char *copy;

	/* The copy is ended by a NUL; the pool has room for every pattern of the text. */
	copy = *pool;
	memcpy(copy, word->start, word->length);
	copy[word->length] = '\0';
	*pool = copy + word->length + 1U;

	/* The list keeps the pointer. */
	slot = zc_vec_push(list);
	*slot = copy;

	/* Succeeded. */
	return 0;
}

/* Tells whether a pattern has a character fnmatch treats specially: 1 or 0. */
static int
is_glob(
	const char *pattern)
{
	/* The characters * ? and [ start a wildcard. */
	if (strpbrk(pattern, "*?[") != NULL)
		return 1;

	/* An exact name. */
	return 0;
}

/* Tells whether the list holds the name as an exact pattern: 1 or 0. */
static int
has_exact(
	const struct zc_vec *list,
	const char *name)
{
	const char *pattern;
	size_t index;

	/* Compares the name with each pattern that is not a wildcard. */
	for (index = 0; index < list->count; index++) {
		pattern = *(const char **)zc_vec_at(list, index);
		if (is_glob(pattern) != 0)
			continue;
		if (strcmp(pattern, name) == 0)
			return 1;
	}

	/* Not in the list. */
	return 0;
}

/* Tells whether the name matches a wildcard pattern of the list: 1 or 0. */
static int
has_glob_match(
	const struct zc_vec *list,
	const char *name)
{
	const char *pattern;
	size_t index;

	/* Matches the name with each wildcard pattern but the lone "*", which comes last of all. */
	for (index = 0; index < list->count; index++) {
		pattern = *(const char **)zc_vec_at(list, index);
		if (is_glob(pattern) == 0)
			continue;
		if (strcmp(pattern, "*") == 0)
			continue;
		if (fnmatch(pattern, name, 0) == 0)
			return 1;
	}

	/* No pattern matches. */
	return 0;
}

/* Tells whether the list holds the pattern that is only "*": 1 or 0. */
static int
has_star(
	const struct zc_vec *list)
{
	const char *pattern;
	size_t index;

	/* Looks for the lone "*". */
	for (index = 0; index < list->count; index++) {
		pattern = *(const char **)zc_vec_at(list, index);
		if (strcmp(pattern, "*") == 0)
			return 1;
	}

	/* The list has none. */
	return 0;
}

/*
 * Tells whether the script makes a name local: 1 or 0.  An exact global name comes first, then an exact local one,
 * then a wildcard global one, then a wildcard local one, then a global "*", then a local "*"; a name no pattern
 * matches is exported.
 *
 * Procedure referenced: GNU ld and lld try a pattern that is only "*" after every other pattern, so that
 * "{ global: *; local: foo_*; };" keeps foo_a local.
 */
static int
symbol_is_local(
	const struct lk_version_script *script,
	const char *name)
{
	/* The name is written out in "global:". */
	if (has_exact(&script->global_patterns, name) != 0)
		return 0;

	/* The name is written out in "local:". */
	if (has_exact(&script->local_patterns, name) != 0)
		return 1;

	/* A wildcard of "global:" matches. */
	if (has_glob_match(&script->global_patterns, name) != 0)
		return 0;

	/* A wildcard of "local:" matches. */
	if (has_glob_match(&script->local_patterns, name) != 0)
		return 1;

	/* "global:" has the lone "*". */
	if (has_star(&script->global_patterns) != 0)
		return 0;

	/* "local:" has the lone "*". */
	if (has_star(&script->local_patterns) != 0)
		return 1;

	/* Nothing names it: it stays exported. */
	return 0;
}
