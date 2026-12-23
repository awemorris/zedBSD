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
	TOKEN_STRING,	/* "...": a name that is no pattern, or the language of an extern block */
	TOKEN_BAD	/* a character that starts no token, or a comment or a string that never ends */
};

/*
 * Where the reader is in the text.
 */
struct reader {
	const char *cursor;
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
static int read_label(struct reader *reader, const struct token *word, int *local, unsigned *seen);
static int read_extern(struct reader *reader, int local);
static int expect_token(struct reader *reader, enum token_kind kind, const char *message);
static void reader_error(const struct reader *reader, unsigned long line, const char *message);
static void next_token(struct reader *reader, struct token *token);
static int token_is(const struct token *token, const char *text);
static int is_word_char(int letter);
static const char *copy_text(struct reader *reader, const struct token *token);
static void add_pattern(struct reader *reader, const struct token *token, int local, int cplusplus);
static int index_exact(const struct lk_version_script *script, struct zc_hash *exact, struct zc_diag *diag);
static int is_exact(const struct lk_version_pattern *pattern);
static int is_star(const struct lk_version_pattern *pattern);
static const struct lk_version_pattern *match_pattern(const struct lk_version_script *script, const struct zc_hash *exact, const char *name);
static const struct lk_version_pattern *match_wildcards(const struct lk_version_script *script, const char *name, int star);
static int has_cplusplus(const struct lk_version_script *script);
static int is_mangled(const char *name);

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
	const struct lk_version_pattern *pattern;
	struct lk_symbol *symbol;
	struct zc_hash exact;
	size_t index;
	int cplusplus;
	int status;

	/* The names written out in full are looked up in a table. */
	zc_hash_init(&exact);
	status = index_exact(script, &exact, ctx->diag);
	if (status != 0) {
		zc_hash_free(&exact);
		return -1;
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
		if (cplusplus != 0 && is_mangled(symbol->name) != 0 && (pattern == NULL || is_exact(pattern) == 0)) {
			zc_error(ctx->diag, NULL, "cannot tell whether an extern \"C++\" pattern of the version script names `%s': mangled names are not read", symbol->name);
			zc_hash_free(&exact);
			return -1;
		}

		/* A name no pattern matches stays exported. */
		if (pattern != NULL && pattern->local != 0)
			symbol->version_local = 1;
	}
	zc_hash_free(&exact);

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
	/* The patterns and the text they point into. */
	zc_vec_free(&script->patterns);
	free(script->text);
	script->text = NULL;
}

/* Reads the one node of the script and what must follow it: 0, or -1 after a diagnostic. */
static int
read_script(
	struct reader *reader)
{
	struct token token;
	int status;

	/* The node opens with a brace; a name before it is a named version node, which this linker does not have. */
	next_token(reader, &token);
	if (token.kind == TOKEN_WORD) {
		reader_error(reader, token.line, "named version nodes are not supported");
		return -1;
	}
	if (token.kind != TOKEN_LBRACE) {
		if (token.kind != TOKEN_BAD)
			reader_error(reader, token.line, "expected `{' at the start of the version script");
		return -1;
	}
	status = read_node(reader);
	if (status != 0)
		return -1;

	/* A semicolon follows the closing brace and nothing follows it. */
	status = expect_token(reader, TOKEN_SEMICOLON, "expected `;' after `}' in the version script");
	if (status != 0)
		return -1;
	status = expect_token(reader, TOKEN_END, "more than one version node is not supported");
	if (status != 0)
		return -1;

	/* Succeeded: the whole script was read. */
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

/* Adds a pattern to the script. */
static void
add_pattern(
	struct reader *reader,
	const struct token *token,
	int local,
	int cplusplus)
{
	struct lk_version_pattern *pattern;

	/* A name in double quotes has no wildcard characters. */
	pattern = zc_vec_push(&reader->script->patterns);
	pattern->text = copy_text(reader, token);
	pattern->local = local;
	pattern->cplusplus = cplusplus;
	pattern->literal = 0;
	if (token->kind == TOKEN_STRING)
		pattern->literal = 1;
}

/* Puts each name written out in full into the table with its pattern: 0, or -1 after a diagnostic when one is both global and local. */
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
		if (is_exact(pattern) == 0)
			continue;

		/* The first pattern of a name stays; the same name on both sides is a contradiction. */
		length = strlen(pattern->text);
		first = zc_hash_get(exact, pattern->text, length);
		if (first == NULL) {
			zc_hash_put(exact, pattern->text, length, pattern);
			continue;
		}
		if (first->local != pattern->local) {
			zc_error(diag, NULL, "the version script makes `%s' both global and local", pattern->text);
			return -1;
		}
	}

	/* Succeeded: the names are in the table. */
	return 0;
}

/* Tells whether a pattern is a name, with no character fnmatch treats specially: 1 or 0. */
static int
is_exact(
	const struct lk_version_pattern *pattern)
{
	/* The characters * ? and [ start a wildcard, except in double quotes. */
	if (pattern->literal == 0 && strpbrk(pattern->text, "*?[") != NULL)
		return 0;

	/* An exact name. */
	return 1;
}

/* Tells whether a pattern is only "*": 1 or 0. */
static int
is_star(
	const struct lk_version_pattern *pattern)
{
	/* In double quotes it would be a name. */
	if (pattern->literal != 0)
		return 0;
	if (strcmp(pattern->text, "*") != 0)
		return 0;

	/* The lone "*". */
	return 1;
}

/*
 * Returns the pattern that decides a name, or NULL when no pattern matches it.  The name written out comes first,
 * then the wildcards, then the lone "*"; of the wildcards that match, a global one comes before a local one.
 *
 * Procedure referenced: GNU ld and lld try a pattern that is only "*" after every other pattern, so that
 * "{ global: *; local: foo_*; };" keeps foo_a local.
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
	pattern = match_wildcards(script, name, 0);
	if (pattern != NULL)
		return pattern;

	/* The lone "*", if there is one. */
	pattern = match_wildcards(script, name, 1);
	return pattern;
}

/* Returns the wildcard that decides a name, of the lone "*" patterns (star 1) or of the others (star 0), or NULL when none matches. */
static const struct lk_version_pattern *
match_wildcards(
	const struct lk_version_script *script,
	const char *name,
	int star)
{
	const struct lk_version_pattern *pattern;
	const struct lk_version_pattern *found;
	size_t index;

	/* A global pattern decides at once; a local one waits for a global one. */
	found = NULL;
	for (index = 0; index < script->patterns.count; index++) {
		pattern = zc_vec_at(&script->patterns, index);
		if (is_exact(pattern) != 0 || is_star(pattern) != star)
			continue;
		if (star == 0 && fnmatch(pattern->text, name, 0) != 0)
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
		if (pattern->cplusplus != 0 && is_star(pattern) == 0)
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
