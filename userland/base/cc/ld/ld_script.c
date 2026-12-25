/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reader of linker scripts: it turns the text of a script into the tree
 * of ld_script.h.
 *
 * The text is read token by token with two ways of splitting it.  In the
 * patterns of an input section description, and in the arguments of
 * OUTPUT_FORMAT, OUTPUT_ARCH and ENTRY, a word is any run of characters but
 * blanks and ( ) { } ; , and the double quote.  Everywhere else operators
 * split the words.  The reader looks ahead without moving, so that it can
 * tell an assignment from a description before it takes either.  Scanning a
 * token reports nothing; the message is written by whoever finds the token
 * unusable.  The reading stops at the first error.
 *
 * Format referenced: the GNU ld manual, "Linker Scripts".
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ld/ld_script.h"

/*
 * The alignment of what the reader puts in the arena; the nodes hold 64-bit numbers.
 */
#define SCRIPT_ALIGN		8U

/*
 * The most bytes of a token a message shows.
 */
#define TOKEN_SHOWN_MAX		200U

/*
 * How many levels of binary operators an expression has.
 */
#define BINARY_LEVELS		10

/*
 * What one token of the script is.
 */
enum token_kind {
	TOKEN_END,		/* the end of the text */
	TOKEN_WORD,		/* a name or a pattern */
	TOKEN_NUMBER,		/* a run that begins with a digit, outside patterns */
	TOKEN_STRING,		/* "...": the text between the quotes */
	TOKEN_PUNCT,		/* an operator or a punctuation mark */
	TOKEN_BAD		/* no token: problem says why */
};

/*
 * Why a token is bad.
 */
enum token_problem {
	PROBLEM_NONE,
	PROBLEM_COMMENT,	/* a comment that never ends */
	PROBLEM_STRING,		/* a string that does not end on its line */
	PROBLEM_CHARACTER	/* a byte that starts no token */
};

/*
 * How the text is split into words.
 */
enum lex_mode {
	MODE_EXPRESSION,	/* operators split the words */
	MODE_STATEMENT,		/* as MODE_EXPRESSION, but "/DISCARD/" is one word: the start of a statement of SECTIONS */
	MODE_PATTERN		/* a word is any run but blanks and ( ) { } ; , " */
};

/*
 * One scanned token, and where the text goes on after it.
 */
struct token {
	enum token_kind kind;
	enum token_problem problem;
	unsigned char byte;		/* the byte of PROBLEM_CHARACTER */
	const char *start;		/* of a string: after the opening quote */
	size_t length;
	unsigned long line;		/* 1-based */
	const char *next;		/* the byte after the token */
	unsigned long next_line;
};

/*
 * Where the reader is in the text, and what it is building.
 */
struct reader {
	const char *cursor;
	const char *end;		/* the byte after the last one of the text */
	unsigned long line;		/* 1-based line of the cursor */
	const char *path;		/* for the messages */
	struct zc_arena *arena;		/* the script and all it holds */
	struct zc_diag *diag;
	const struct zc_target *target;	/* NULL: OUTPUT_FORMAT and OUTPUT_ARCH are not checked */
	struct lk_script *script;
	struct zc_vec segment_uses;	/* struct segment_use, each :segment written, checked once PHDRS has been read */
	struct zc_vec plain_names;	/* const char *, the names assigned so far other than by PROVIDE */
	int sections_seen;		/* a SECTIONS command has been read */
	unsigned nesting;		/* expressions and unary operators the reader is inside */
};

/*
 * One :segment of an output section and the line it was written on.
 */
struct segment_use {
	const char *name;
	unsigned long line;
};

/*
 * The names OUTPUT_FORMAT and OUTPUT_ARCH give a CPU.
 */
struct target_names {
	enum zc_arch arch;
	const char *format;
	const char *machine;
};

/*
 * One binary operator and the level that says how tightly it binds, 0 the loosest.
 */
struct binary_operator {
	const char *text;
	int level;
	enum lk_operator op;
};

/*
 * One assignment operator and the operation it does before it stores.
 */
struct assignment_operator {
	const char *text;
	enum lk_operator op;		/* LK_OP_NONE for "=" */
};

/*
 * The functions of an expression whose argument is the name of a section.
 */
struct section_function {
	const char *text;
	enum lk_expr_kind kind;
};

/*
 * The keywords the reader dispatches on where a statement starts.
 */
enum keyword {
	KEYWORD_NONE,
	KEYWORD_ASSERT,
	KEYWORD_ENTRY,
	KEYWORD_HIDDEN,
	KEYWORD_KEEP,
	KEYWORD_OUTPUT_ARCH,
	KEYWORD_OUTPUT_FORMAT,
	KEYWORD_PHDRS,
	KEYWORD_PROVIDE,
	KEYWORD_PROVIDE_HIDDEN,
	KEYWORD_SECTIONS
};

/*
 * One word and the keyword it is.
 */
struct keyword_word {
	const char *text;
	enum keyword keyword;
};

/*
 * One word of an expression and the node it makes: a unary operator or a function.
 */
struct unary_word {
	const char *text;
	enum lk_operator op;
};

/*
 * One function of one or two expressions and the node it makes.
 */
struct function_word {
	const char *text;
	enum lk_expr_kind kind;
};

/*
 * The keywords.  A constant table.
 */
static const struct keyword_word keyword_words[] = {
	{ "ASSERT", KEYWORD_ASSERT },
	{ "ENTRY", KEYWORD_ENTRY },
	{ "HIDDEN", KEYWORD_HIDDEN },
	{ "KEEP", KEYWORD_KEEP },
	{ "OUTPUT_ARCH", KEYWORD_OUTPUT_ARCH },
	{ "OUTPUT_FORMAT", KEYWORD_OUTPUT_FORMAT },
	{ "PHDRS", KEYWORD_PHDRS },
	{ "PROVIDE", KEYWORD_PROVIDE },
	{ "PROVIDE_HIDDEN", KEYWORD_PROVIDE_HIDDEN },
	{ "SECTIONS", KEYWORD_SECTIONS }
};

/*
 * The unary operators.  A constant table.
 */
static const struct unary_word unary_operators[] = {
	{ "-", LK_OP_NEGATE },
	{ "~", LK_OP_COMPLEMENT },
	{ "!", LK_OP_NOT },
	{ "+", LK_OP_PLUS }
};

/*
 * The functions of expressions.  A constant table.
 */
static const struct function_word expression_functions[] = {
	{ "ABSOLUTE", LK_EXPR_ABSOLUTE },
	{ "ALIGN", LK_EXPR_ALIGN },
	{ "MAX", LK_EXPR_MAX },
	{ "MIN", LK_EXPR_MIN }
};

/*
 * The words of a program header the linker does not take.  A constant table.
 */
static const char *const phdr_refused_words[] = {
	"FILEHDR", "PHDRS", "AT"
};

/*
 * The names of the CPUs the linker's script reader knows.  A constant table.
 */
static const struct target_names known_targets[] = {
	{ ZC_ARCH_X86_64, "elf64-x86-64", "i386:x86-64" },
	{ ZC_ARCH_ARM64, "elf64-littleaarch64", "aarch64" },
	{ ZC_ARCH_RISCV64, "elf64-littleriscv", "riscv" }
};

/*
 * The operators and marks outside patterns, each longer one before the shorter ones it begins with.  A constant table.
 */
static const char *const punctuation[] = {
	"<<=", ">>=",
	"<<", ">>", "<=", ">=", "==", "!=", "&&", "||", "+=", "-=", "*=", "/=", "&=", "|=",
	"{", "}", "(", ")", ":", ";", ",", "=", "+", "-", "*", "/", "%", "&", "|", "^", "~", "!", "<", ">", "?"
};

/*
 * The binary operators by precedence, as C has them.  A constant table.
 */
static const struct binary_operator binary_operators[] = {
	{ "||", 0, LK_OP_LOGICAL_OR },
	{ "&&", 1, LK_OP_LOGICAL_AND },
	{ "|", 2, LK_OP_OR },
	{ "^", 3, LK_OP_XOR },
	{ "&", 4, LK_OP_AND },
	{ "==", 5, LK_OP_EQUAL },
	{ "!=", 5, LK_OP_NOT_EQUAL },
	{ "<", 6, LK_OP_LESS },
	{ "<=", 6, LK_OP_LESS_EQUAL },
	{ ">", 6, LK_OP_GREATER },
	{ ">=", 6, LK_OP_GREATER_EQUAL },
	{ "<<", 7, LK_OP_SHIFT_LEFT },
	{ ">>", 7, LK_OP_SHIFT_RIGHT },
	{ "+", 8, LK_OP_ADD },
	{ "-", 8, LK_OP_SUBTRACT },
	{ "*", 9, LK_OP_MULTIPLY },
	{ "/", 9, LK_OP_DIVIDE },
	{ "%", 9, LK_OP_REMAINDER }
};

/*
 * The assignment operators.  A constant table.
 */
static const struct assignment_operator assignment_operators[] = {
	{ "=", LK_OP_NONE },
	{ "+=", LK_OP_ADD },
	{ "-=", LK_OP_SUBTRACT },
	{ "*=", LK_OP_MULTIPLY },
	{ "/=", LK_OP_DIVIDE },
	{ "<<=", LK_OP_SHIFT_LEFT },
	{ ">>=", LK_OP_SHIFT_RIGHT },
	{ "&=", LK_OP_AND },
	{ "|=", LK_OP_OR }
};

/*
 * The functions whose argument is a section.  A constant table.
 */
static const struct section_function section_functions[] = {
	{ "ADDR", LK_EXPR_ADDR },
	{ "LOADADDR", LK_EXPR_LOADADDR },
	{ "SIZEOF", LK_EXPR_SIZEOF },
	{ "ALIGNOF", LK_EXPR_ALIGNOF }
};

/*
 * The words of the script language the linker does not take.  A constant table.
 */
static const char *const unsupported_words[] = {
	"INSERT", "MEMORY", "OVERLAY", "INCLUDE", "INPUT", "GROUP", "REGION_ALIAS", "VERSION", "EXTERN",
	"BYTE", "SHORT", "LONG", "QUAD", "FILL", "DEFINED", "CONSTANT", "CREATE_OBJECT_SYMBOLS",
	"CONSTRUCTORS", "FILEHDR", "INPUT_SECTION_FLAGS"
};

/*
 * The words that are not the file pattern of an input section description, so that one in its place is an error.  A constant table.
 */
static const char *const reserved_words[] = {
	"ENTRY", "OUTPUT_FORMAT", "OUTPUT_ARCH", "SECTIONS", "PHDRS", "ASSERT",
	"PROVIDE", "HIDDEN", "PROVIDE_HIDDEN", "KEEP", "EXCLUDE_FILE"
};

static int read_script(struct reader *reader);
static int read_command(struct reader *reader);
static int read_target_name(struct reader *reader, int machine);
static int read_entry(struct reader *reader);
static int read_phdrs(struct reader *reader);
static int read_phdr(struct reader *reader);
static int read_sections(struct reader *reader);
static int read_section_statement(struct reader *reader);
static int read_assignment(struct reader *reader, struct zc_vec *container);
static int read_provide(struct reader *reader, struct zc_vec *container);
static int read_assert(struct reader *reader, struct zc_vec *container);
static int read_output(struct reader *reader);
static int read_output_header(struct reader *reader, struct lk_script_output *output);
static int read_output_attributes(struct reader *reader, struct lk_script_output *output);
static int read_output_body(struct reader *reader, struct lk_script_output *output);
static int read_output_statement(struct reader *reader, struct lk_script_output *output);
static int read_output_tail(struct reader *reader, struct lk_script_output *output);
static int read_region_refusal(struct reader *reader);
static int read_input(struct reader *reader, struct lk_script_output *output, int keep);
static int read_patterns(struct reader *reader, struct lk_statement *statement);
static int read_excluded(struct reader *reader, const char ***excluded, size_t *count);
static struct lk_expr *read_expression(struct reader *reader);
static struct lk_expr *read_binary(struct reader *reader, int level);
static struct lk_expr *read_unary(struct reader *reader);
static struct lk_expr *read_primary(struct reader *reader);
static struct lk_expr *read_word_primary(struct reader *reader, const struct token *word);
static struct lk_expr *read_section_function(struct reader *reader, enum lk_expr_kind kind, unsigned long line);
static struct lk_expr *read_number(struct reader *reader, const struct token *token);
static struct lk_expr *new_node(struct reader *reader, enum lk_expr_kind kind, unsigned long line, struct lk_expr *a, struct lk_expr *b, struct lk_expr *c);
static struct lk_statement *new_statement(struct reader *reader, enum lk_statement_kind kind, unsigned long line, struct zc_vec *container);
static void add_name(struct zc_vec *names, const char *name);
static int has_name(const struct zc_vec *names, const char *name);
static const char *copy_name(struct reader *reader, const struct token *token);
static int enter_nesting(struct reader *reader, unsigned long line);
static void scan_token(const char *cursor, const char *end, unsigned long line, enum lex_mode mode, struct token *token);
static int skip_blanks(const char **cursor, const char *end, unsigned long *line, unsigned long *comment_line);
static void scan_pattern(const char *end, struct token *token);
static void scan_expression(const char *end, enum lex_mode mode, struct token *token);
static int is_pattern_char(unsigned char letter);
static int is_name_start(unsigned char letter);
static int is_name_char(unsigned char letter);
static int digit_value(unsigned char letter);
static void peek_token(const struct reader *reader, enum lex_mode mode, struct token *token);
static void peek_after(const struct reader *reader, const struct token *prior, enum lex_mode mode, struct token *token);
static void take_token(struct reader *reader, const struct token *token);
static int expect_punct(struct reader *reader, enum lex_mode mode, const char *text);
static int token_is(const struct token *token, const char *text);
static int token_is_name(const struct token *token);
static int has_colon(const struct token *token);
static int is_quoted_dot(const struct token *token);
static int starts_assignment(const struct reader *reader, const struct token *name);
static int is_unsupported(const struct reader *reader, const struct token *token);
static int has_prefix(const struct token *token, const char *prefix);
static enum keyword keyword_of(const struct token *token);
static int is_in_list(const struct token *token, const char *const *list, size_t count);
static void set_location(const struct reader *reader, unsigned long line, struct zc_loc *loc);
static void fail_expected(const struct reader *reader, const struct token *token, const char *expected);
static void fail_unsupported(const struct reader *reader, unsigned long line, const char *text, size_t length);
static void fail_line(const struct reader *reader, unsigned long line, const char *message);
static void fail_name(const struct reader *reader, unsigned long line, const char *before, const char *name, const char *after);

/*
 * Reads a linker script from text.
 */
struct lk_script *
lk_script_read(
	struct zc_arena *arena,
	const char *path,
	const char *text,
	size_t length,
	const struct zc_target *target,
	struct zc_diag *diag)
{
	struct lk_script *script;
	struct reader reader;
	int status;

	/* An empty script may come with no bytes at all. */
	if (text == NULL)
		text = "";

	/* The script starts empty, so that it can be freed after a failure. */
	script = zc_arena_alloc(arena, sizeof(*script), SCRIPT_ALIGN);
	script->path = zc_arena_strndup(arena, path, strlen(path));
	zc_vec_init(&script->segments, sizeof(struct lk_script_segment));
	zc_vec_init(&script->statements, sizeof(struct lk_statement *));
	zc_vec_init(&script->assigned_names, sizeof(const char *));
	zc_vec_init(&script->referenced_names, sizeof(const char *));

	/* The reader starts at the first line. */
	reader.cursor = text;
	reader.end = text + length;
	reader.line = 1;
	reader.path = script->path;
	reader.arena = arena;
	reader.diag = diag;
	reader.target = target;
	reader.script = script;
	reader.sections_seen = 0;
	reader.nesting = 0;
	zc_vec_init(&reader.segment_uses, sizeof(struct segment_use));
	zc_vec_init(&reader.plain_names, sizeof(const char *));

	/* Reads it all. */
	status = read_script(&reader);
	zc_vec_free(&reader.segment_uses);
	zc_vec_free(&reader.plain_names);
	if (status != 0) {
		lk_script_free(script);
		return NULL;
	}

	/* Succeeded: the caller owns the tree. */
	return script;
}

/*
 * Reads the linker script of the file at path.
 */
struct lk_script *
lk_script_load(
	struct zc_arena *arena,
	const char *path,
	const struct zc_target *target,
	struct zc_diag *diag)
{
	struct zc_buf contents;
	struct lk_script *script;
	const char *text;
	int status;

	/* The whole file. */
	zc_buf_init(&contents);
	status = zc_file_read(path, &contents);
	if (status != 0) {
		zc_error(diag, NULL, "%s: cannot read: %s", path, strerror(status));
		zc_buf_free(&contents);
		return NULL;
	}

	/* An empty file leaves no bytes. */
	text = (const char *)contents.data;
	if (contents.length == 0)
		text = "";

	/* The tree copies what it keeps, so the bytes can go. */
	script = lk_script_read(arena, path, text, contents.length, target, diag);
	zc_buf_free(&contents);

	/* The tree, or NULL after the reader's message. */
	return script;
}

/*
 * Releases the arrays of a script.
 */
void
lk_script_free(
	struct lk_script *script)
{
	struct lk_statement *statement;
	struct lk_statement *inner;
	size_t index;
	size_t item;

	/* Each output section, the orphans the layout added among them, holds the arrays of its descriptions. */
	for (index = 0; index < script->statements.count; index++) {
		statement = *(struct lk_statement **)zc_vec_at(&script->statements, index);
		if (statement->kind != LK_STATEMENT_OUTPUT && statement->kind != LK_STATEMENT_ORPHAN)
			continue;

		/* The descriptions of the output section. */
		for (item = 0; item < statement->output->statements.count; item++) {
			inner = *(struct lk_statement **)zc_vec_at(&statement->output->statements, item);
			if (inner->kind != LK_STATEMENT_INPUT)
				continue;
			zc_vec_free(&inner->patterns);
			zc_vec_free(&inner->members);
		}
		zc_vec_free(&statement->output->statements);
	}

	/* The arrays of the script itself. */
	zc_vec_free(&script->segments);
	zc_vec_free(&script->statements);
	zc_vec_free(&script->assigned_names);
	zc_vec_free(&script->referenced_names);
}

/* Reads the commands of the script and checks what can only be checked at its end: 0, or -1 after a diagnostic. */
static int
read_script(
	struct reader *reader)
{
	struct lk_script_segment *segment;
	const struct segment_use *use;
	struct token token;
	size_t index;
	size_t item;
	int differs;
	int status;

	/* One command after another, up to the end of the text. */
	for (;;) {
		peek_token(reader, MODE_EXPRESSION, &token);
		if (token.kind == TOKEN_END)
			break;
		status = read_command(reader);
		if (status != 0)
			return -1;
	}

	/* The layout of the output comes from SECTIONS. */
	if (reader->sections_seen == 0) {
		fail_line(reader, token.line, "the linker script has no SECTIONS");
		return -1;
	}

	/* Each :segment names a program header of PHDRS. */
	for (index = 0; index < reader->segment_uses.count; index++) {
		use = zc_vec_at(&reader->segment_uses, index);
		differs = 1;
		for (item = 0; item < reader->script->segments.count; item++) {
			segment = zc_vec_at(&reader->script->segments, item);
			differs = strcmp(segment->name, use->name);
			if (differs == 0)
				break;
		}

		/* PHDRS has no header of that name. */
		if (differs != 0) {
			fail_name(reader, use->line, "the segment `", use->name, "' is not in PHDRS");
			return -1;
		}
	}

	/* Succeeded: the whole script was read. */
	return 0;
}

/* Reads one command of the script: 0, or -1 after a diagnostic. */
static int
read_command(
	struct reader *reader)
{
	struct token token;
	enum keyword keyword;
	int unsupported;
	int status;

	/* A lone semicolon is allowed between commands. */
	peek_token(reader, MODE_EXPRESSION, &token);
	status = token_is(&token, ";");
	if (status != 0) {
		take_token(reader, &token);
		return 0;
	}

	/* Every command begins with a word. */
	status = token_is_name(&token);
	if (status == 0) {
		fail_expected(reader, &token, "command");
		return -1;
	}

	/* An assignment is told by its operator, whatever its name is. */
	status = starts_assignment(reader, &token);
	if (status != 0) {
		status = read_assignment(reader, &reader->script->statements);
		if (status != 0)
			return -1;
		return 0;
	}

	/* The commands that are keywords. */
	keyword = keyword_of(&token);
	switch (keyword) {
	case KEYWORD_PROVIDE:
	case KEYWORD_HIDDEN:
	case KEYWORD_PROVIDE_HIDDEN:
		status = read_provide(reader, &reader->script->statements);
		break;
	case KEYWORD_ASSERT:
		status = read_assert(reader, &reader->script->statements);
		break;
	case KEYWORD_ENTRY:
		status = read_entry(reader);
		break;
	case KEYWORD_OUTPUT_FORMAT:
		status = read_target_name(reader, 0);
		break;
	case KEYWORD_OUTPUT_ARCH:
		status = read_target_name(reader, 1);
		break;
	case KEYWORD_PHDRS:
		status = read_phdrs(reader);
		break;
	case KEYWORD_SECTIONS:
		status = read_sections(reader);
		break;
	default:
		unsupported = is_unsupported(reader, &token);
		if (unsupported != 0) {
			fail_unsupported(reader, token.line, token.start, token.length);
			return -1;
		}
		fail_expected(reader, &token, "command");
		return -1;
	}
	if (status != 0)
		return -1;

	/* Succeeded: the command was read. */
	return 0;
}

/* Reads OUTPUT_FORMAT(name), or OUTPUT_ARCH(name) when machine is set, and checks the name against the target: 0, or -1 after a diagnostic. */
static int
read_target_name(
	struct reader *reader,
	int machine)
{
	struct token keyword;
	struct token name;
	const char *expected;
	const char *written;
	struct zc_loc loc;
	size_t index;
	int status;

	/* The keyword and the parenthesis. */
	peek_token(reader, MODE_EXPRESSION, &keyword);
	take_token(reader, &keyword);
	status = expect_punct(reader, MODE_PATTERN, "(");
	if (status != 0)
		return -1;

	/* The name, read as a pattern word since it holds "-" and ":". */
	peek_token(reader, MODE_PATTERN, &name);
	status = token_is_name(&name);
	if (status == 0) {
		fail_expected(reader, &name, "name");
		return -1;
	}
	take_token(reader, &name);
	status = expect_punct(reader, MODE_PATTERN, ")");
	if (status != 0)
		return -1;

	/* A link with no target takes any name. */
	if (reader->target == NULL)
		return 0;

	/* The name the target has, if the reader knows one for it. */
	expected = NULL;
	for (index = 0; index < ZC_COUNTOF(known_targets); index++) {
		if (known_targets[index].arch != reader->target->arch)
			continue;
		expected = known_targets[index].format;
		if (machine != 0)
			expected = known_targets[index].machine;
	}

	/* The name written must be that one. */
	written = copy_name(reader, &name);
	status = 1;
	if (expected != NULL)
		status = strcmp(written, expected);
	if (status != 0) {
		set_location(reader, name.line, &loc);
		zc_error(reader->diag, &loc, "the linker script is for `%s', not for %s", written, reader->target->name);
		return -1;
	}

	/* Succeeded: the script is for this target. */
	return 0;
}

/* Reads ENTRY(name): 0, or -1 after a diagnostic. */
static int
read_entry(
	struct reader *reader)
{
	struct token keyword;
	struct token name;
	int status;

	/* The keyword and the parenthesis. */
	peek_token(reader, MODE_EXPRESSION, &keyword);
	take_token(reader, &keyword);
	status = expect_punct(reader, MODE_PATTERN, "(");
	if (status != 0)
		return -1;

	/* The symbol. */
	peek_token(reader, MODE_PATTERN, &name);
	status = token_is_name(&name);
	if (status == 0) {
		fail_expected(reader, &name, "name");
		return -1;
	}
	take_token(reader, &name);
	reader->script->entry = copy_name(reader, &name);

	/* The closing parenthesis. */
	status = expect_punct(reader, MODE_PATTERN, ")");
	if (status != 0)
		return -1;

	/* Succeeded: the entry symbol is noted. */
	return 0;
}

/* Reads PHDRS { ... }: 0, or -1 after a diagnostic. */
static int
read_phdrs(
	struct reader *reader)
{
	struct token token;
	int status;

	/* The keyword, which stands only once in a script, and the brace. */
	peek_token(reader, MODE_EXPRESSION, &token);
	if (reader->script->has_phdrs != 0) {
		fail_line(reader, token.line, "the linker script has more than one PHDRS");
		return -1;
	}
	take_token(reader, &token);
	status = expect_punct(reader, MODE_EXPRESSION, "{");
	if (status != 0)
		return -1;
	reader->script->has_phdrs = 1;

	/* One program header after another, up to the closing brace. */
	for (;;) {
		peek_token(reader, MODE_EXPRESSION, &token);
		status = token_is(&token, "}");
		if (status != 0)
			break;

		/* The text ended inside PHDRS. */
		if (token.kind == TOKEN_END) {
			fail_expected(reader, &token, "}");
			return -1;
		}
		status = read_phdr(reader);
		if (status != 0)
			return -1;
	}
	take_token(reader, &token);

	/* Succeeded: the headers are listed. */
	return 0;
}

/* Reads one program header: name PT_LOAD [FLAGS(expr)] ; : 0, or -1 after a diagnostic. */
static int
read_phdr(
	struct reader *reader)
{
	struct lk_script_segment *segment;
	struct lk_script_segment *earlier;
	struct token name;
	struct token type;
	struct token word;
	struct lk_expr *flags;
	const char *written;
	size_t index;
	int refused;
	int status;
	int same;

	/* The name of the segment. */
	peek_token(reader, MODE_EXPRESSION, &name);
	status = token_is_name(&name);
	if (status == 0) {
		fail_expected(reader, &name, "name");
		return -1;
	}
	take_token(reader, &name);
	written = copy_name(reader, &name);

	/* Each segment is listed once. */
	for (index = 0; index < reader->script->segments.count; index++) {
		earlier = zc_vec_at(&reader->script->segments, index);
		same = strcmp(earlier->name, written);
		if (same == 0) {
			fail_name(reader, name.line, "the segment `", written, "' is listed twice");
			return -1;
		}
	}

	/* Only loadable segments are written from a script. */
	peek_token(reader, MODE_EXPRESSION, &type);
	status = token_is(&type, "PT_LOAD");
	if (status == 0) {
		if (type.kind == TOKEN_WORD || type.kind == TOKEN_NUMBER) {
			fail_unsupported(reader, type.line, type.start, type.length);
			return -1;
		}
		fail_expected(reader, &type, "PT_LOAD");
		return -1;
	}
	take_token(reader, &type);

	/* The words after the type, up to the semicolon. */
	flags = NULL;
	for (;;) {
		peek_token(reader, MODE_EXPRESSION, &word);
		status = token_is(&word, ";");
		if (status != 0)
			break;

		/* FLAGS gives the permissions. */
		status = token_is(&word, "FLAGS");
		if (status == 0) {
			refused = is_in_list(&word, phdr_refused_words, ZC_COUNTOF(phdr_refused_words));
			if (refused != 0) {
				fail_unsupported(reader, word.line, word.start, word.length);
				return -1;
			}
			fail_expected(reader, &word, ";");
			return -1;
		}
		take_token(reader, &word);
		status = expect_punct(reader, MODE_EXPRESSION, "(");
		if (status != 0)
			return -1;
		flags = read_expression(reader);
		if (flags == NULL)
			return -1;
		status = expect_punct(reader, MODE_EXPRESSION, ")");
		if (status != 0)
			return -1;
	}
	take_token(reader, &word);

	/* The header. */
	segment = zc_vec_push(&reader->script->segments);
	segment->name = written;
	segment->type = ZC_PT_LOAD;
	segment->flags = flags;

	/* Succeeded: the header is listed. */
	return 0;
}

/* Reads SECTIONS { ... }: 0, or -1 after a diagnostic. */
static int
read_sections(
	struct reader *reader)
{
	struct token token;
	int status;

	/* The keyword, which stands only once in a script. */
	peek_token(reader, MODE_EXPRESSION, &token);
	if (reader->sections_seen != 0) {
		fail_line(reader, token.line, "the linker script has more than one SECTIONS");
		return -1;
	}
	reader->sections_seen = 1;
	take_token(reader, &token);

	/* The brace. */
	status = expect_punct(reader, MODE_EXPRESSION, "{");
	if (status != 0)
		return -1;

	/* One statement after another, up to the closing brace. */
	for (;;) {
		peek_token(reader, MODE_STATEMENT, &token);
		status = token_is(&token, "}");
		if (status != 0)
			break;
		status = read_section_statement(reader);
		if (status != 0)
			return -1;
	}
	take_token(reader, &token);

	/* Succeeded: the sections are listed. */
	return 0;
}

/* Reads one statement of SECTIONS: 0, or -1 after a diagnostic. */
static int
read_section_statement(
	struct reader *reader)
{
	struct token token;
	enum keyword keyword;
	int unsupported;
	int status;

	/* A lone semicolon is allowed between statements. */
	peek_token(reader, MODE_STATEMENT, &token);
	status = token_is(&token, ";");
	if (status != 0) {
		take_token(reader, &token);
		return 0;
	}

	/* The text ended inside SECTIONS. */
	if (token.kind == TOKEN_END) {
		fail_expected(reader, &token, "}");
		return -1;
	}

	/* Every statement begins with a word. */
	status = token_is_name(&token);
	if (status == 0) {
		fail_expected(reader, &token, "name");
		return -1;
	}

	/* An assignment is told by its operator. */
	status = starts_assignment(reader, &token);
	if (status != 0) {
		status = read_assignment(reader, &reader->script->statements);
		if (status != 0)
			return -1;
		return 0;
	}

	/* The keywords, or else an output section. */
	keyword = keyword_of(&token);
	switch (keyword) {
	case KEYWORD_PROVIDE:
	case KEYWORD_HIDDEN:
	case KEYWORD_PROVIDE_HIDDEN:
		status = read_provide(reader, &reader->script->statements);
		break;
	case KEYWORD_ASSERT:
		status = read_assert(reader, &reader->script->statements);
		break;
	case KEYWORD_ENTRY:
		status = read_entry(reader);
		break;
	default:
		unsupported = is_unsupported(reader, &token);
		if (unsupported != 0) {
			fail_unsupported(reader, token.line, token.start, token.length);
			return -1;
		}
		status = read_output(reader);
		break;
	}
	if (status != 0)
		return -1;

	/* Succeeded: the statement was read. */
	return 0;
}

/* Reads "name op expr ;" into the container, "x op= y" as "x = x op y": 0, or -1 after a diagnostic. */
static int
read_assignment(
	struct reader *reader,
	struct zc_vec *container)
{
	struct lk_statement *statement;
	struct lk_expr *value;
	struct lk_expr *left;
	struct token name;
	struct token operator;
	const char *text;
	enum lk_operator op;
	size_t index;
	int is_dot;
	int status;

	/* The name, then the operator that was seen ahead. */
	peek_token(reader, MODE_EXPRESSION, &name);
	status = is_quoted_dot(&name);
	if (status != 0) {
		fail_expected(reader, &name, "name");
		return -1;
	}
	take_token(reader, &name);
	peek_token(reader, MODE_EXPRESSION, &operator);
	take_token(reader, &operator);
	op = LK_OP_NONE;
	for (index = 0; index < ZC_COUNTOF(assignment_operators); index++) {
		status = token_is(&operator, assignment_operators[index].text);
		if (status != 0)
			op = assignment_operators[index].op;
	}
	text = copy_name(reader, &name);
	is_dot = token_is(&name, ".");

	/* The right side. */
	value = read_expression(reader);
	if (value == NULL)
		return -1;

	/* A compound assignment changes a value the script has given: without an earlier plain assignment, a PROVIDE that loses would leave it reading itself. */
	if (op != LK_OP_NONE && is_dot == 0) {
		status = has_name(&reader->plain_names, text);
		if (status == 0) {
			fail_name(reader, name.line, "the symbol `", text, "' is changed before the linker script assigns it");
			return -1;
		}
	}

	/* A compound assignment reads the name it stores into. */
	if (op != LK_OP_NONE) {
		if (is_dot != 0) {
			left = new_node(reader, LK_EXPR_DOT, name.line, NULL, NULL, NULL);
		} else {
			left = new_node(reader, LK_EXPR_SYMBOL, name.line, NULL, NULL, NULL);
		}
		if (left == NULL)
			return -1;
		if (is_dot == 0) {
			left->name = text;
			add_name(&reader->script->referenced_names, text);
		}
		value = new_node(reader, LK_EXPR_BINARY, name.line, left, value, NULL);
		if (value == NULL)
			return -1;
		value->op = op;
	}

	/* The statement. */
	statement = new_statement(reader, LK_STATEMENT_ASSIGN, name.line, container);
	statement->name = text;
	statement->value = value;
	if (is_dot == 0) {
		add_name(&reader->script->assigned_names, text);
		add_name(&reader->plain_names, text);
	}

	/* The semicolon that ends it. */
	status = expect_punct(reader, MODE_EXPRESSION, ";");
	if (status != 0)
		return -1;

	/* Succeeded: the assignment is listed. */
	return 0;
}

/* Reads PROVIDE(name = expr), HIDDEN(...) or PROVIDE_HIDDEN(...) with its optional semicolon: 0, or -1 after a diagnostic. */
static int
read_provide(
	struct reader *reader,
	struct zc_vec *container)
{
	struct lk_statement *statement;
	struct lk_expr *value;
	struct token keyword;
	struct token name;
	struct token token;
	enum keyword kind;
	int provide;
	int hidden;
	int location_counter;
	int status;

	/* The keyword says whether the name is only provided, hidden or both. */
	peek_token(reader, MODE_EXPRESSION, &keyword);
	take_token(reader, &keyword);
	kind = keyword_of(&keyword);
	provide = 1;
	hidden = 1;
	if (kind == KEYWORD_PROVIDE)
		hidden = 0;
	else if (kind == KEYWORD_HIDDEN)
		provide = 0;

	/* The name, which the location counter cannot be. */
	status = expect_punct(reader, MODE_EXPRESSION, "(");
	if (status != 0)
		return -1;
	peek_token(reader, MODE_EXPRESSION, &name);
	status = token_is_name(&name);
	location_counter = token_is(&name, ".");
	if (location_counter == 0)
		location_counter = is_quoted_dot(&name);
	if (status == 0 || location_counter != 0) {
		fail_expected(reader, &name, "name");
		return -1;
	}
	take_token(reader, &name);

	/* The value. */
	status = expect_punct(reader, MODE_EXPRESSION, "=");
	if (status != 0)
		return -1;
	value = read_expression(reader);
	if (value == NULL)
		return -1;
	status = expect_punct(reader, MODE_EXPRESSION, ")");
	if (status != 0)
		return -1;

	/* The statement. */
	statement = new_statement(reader, LK_STATEMENT_ASSIGN, keyword.line, container);
	statement->name = copy_name(reader, &name);
	statement->value = value;
	statement->provide = provide;
	statement->hidden = hidden;
	add_name(&reader->script->assigned_names, statement->name);

	/* HIDDEN assigns plainly, so a later compound assignment can follow it. */
	if (provide == 0)
		add_name(&reader->plain_names, statement->name);

	/* The semicolon may be left out. */
	peek_token(reader, MODE_EXPRESSION, &token);
	status = token_is(&token, ";");
	if (status != 0)
		take_token(reader, &token);

	/* Succeeded: the assignment is listed. */
	return 0;
}

/* Reads ASSERT(expr, "message") with its optional semicolon: 0, or -1 after a diagnostic. */
static int
read_assert(
	struct reader *reader,
	struct zc_vec *container)
{
	struct lk_statement *statement;
	struct lk_expr *value;
	struct token keyword;
	struct token message;
	struct token token;
	int status;

	/* The keyword. */
	peek_token(reader, MODE_EXPRESSION, &keyword);
	take_token(reader, &keyword);

	/* The condition. */
	status = expect_punct(reader, MODE_EXPRESSION, "(");
	if (status != 0)
		return -1;
	value = read_expression(reader);
	if (value == NULL)
		return -1;
	status = expect_punct(reader, MODE_EXPRESSION, ",");
	if (status != 0)
		return -1;

	/* The message. */
	peek_token(reader, MODE_EXPRESSION, &message);
	if (message.kind != TOKEN_STRING) {
		fail_expected(reader, &message, "string");
		return -1;
	}
	take_token(reader, &message);
	status = expect_punct(reader, MODE_EXPRESSION, ")");
	if (status != 0)
		return -1;

	/* The statement. */
	statement = new_statement(reader, LK_STATEMENT_ASSERT, keyword.line, container);
	statement->value = value;
	statement->message = copy_name(reader, &message);

	/* The semicolon may be left out. */
	peek_token(reader, MODE_EXPRESSION, &token);
	status = token_is(&token, ";");
	if (status != 0)
		take_token(reader, &token);

	/* Succeeded: the check is listed. */
	return 0;
}

/* Reads one output section description: 0, or -1 after a diagnostic. */
static int
read_output(
	struct reader *reader)
{
	struct lk_statement *statement;
	struct lk_statement *earlier;
	struct lk_script_output *output;
	struct token name;
	const char *text;
	size_t index;
	int same;
	int status;

	/* The name; each output section is described once. */
	peek_token(reader, MODE_STATEMENT, &name);
	take_token(reader, &name);
	text = copy_name(reader, &name);
	for (index = 0; index < reader->script->statements.count; index++) {
		earlier = *(struct lk_statement **)zc_vec_at(&reader->script->statements, index);
		if (earlier->kind != LK_STATEMENT_OUTPUT)
			continue;
		same = strcmp(earlier->output->name, text);
		if (same == 0) {
			fail_name(reader, name.line, "the output section `", text, "' is described twice");
			return -1;
		}
	}

	/* The description, listed before it is read so that a failure frees it with the script. */
	output = zc_arena_alloc(reader->arena, sizeof(*output), SCRIPT_ALIGN);
	output->name = text;
	same = strcmp(text, "/DISCARD/");
	if (same == 0)
		output->discard = 1;
	zc_vec_init(&output->statements, sizeof(struct lk_statement *));
	statement = new_statement(reader, LK_STATEMENT_OUTPUT, name.line, &reader->script->statements);
	statement->output = output;

	/* The address and the attributes, the body, and what follows the closing brace. */
	status = read_output_header(reader, output);
	if (status != 0)
		return -1;
	status = read_output_body(reader, output);
	if (status != 0)
		return -1;
	status = read_output_tail(reader, output);
	if (status != 0)
		return -1;

	/* Succeeded: the output section is listed. */
	return 0;
}

/* Reads the address, "(NOLOAD)", the colon and the attributes of an output section: 0, or -1 after a diagnostic. */
static int
read_output_header(
	struct reader *reader,
	struct lk_script_output *output)
{
	struct token token;
	struct token word;
	int status;
	int brace;
	int noload;

	/* Before the colon there may be an address, "(NOLOAD)" or both. */
	peek_token(reader, MODE_EXPRESSION, &token);
	status = token_is(&token, ":");
	brace = token_is(&token, "{");
	if (status == 0 && brace == 0) {
		/* One word ahead tells "(NOLOAD)" from an address in parentheses. */
		noload = 0;
		status = token_is(&token, "(");
		if (status != 0) {
			peek_after(reader, &token, MODE_EXPRESSION, &word);
			noload = token_is(&word, "NOLOAD");
		}
		if (noload == 0) {
			output->address = read_expression(reader);
			if (output->address == NULL)
				return -1;
			peek_token(reader, MODE_EXPRESSION, &token);
			noload = token_is(&token, "(");
		}
		if (noload != 0) {
			status = expect_punct(reader, MODE_EXPRESSION, "(");
			if (status != 0)
				return -1;
			status = expect_punct(reader, MODE_EXPRESSION, "NOLOAD");
			if (status != 0)
				return -1;
			status = expect_punct(reader, MODE_EXPRESSION, ")");
			if (status != 0)
				return -1;
			output->noload = 1;
		}
	}

	/* The colon, then the attributes up to the opening brace. */
	status = expect_punct(reader, MODE_EXPRESSION, ":");
	if (status != 0)
		return -1;
	status = read_output_attributes(reader, output);
	if (status != 0)
		return -1;

	/* Succeeded: the header was read. */
	return 0;
}

/* Reads AT(), ALIGN() and SUBALIGN() up to the opening brace of the body, the last one of a kind counting: 0, or -1 after a diagnostic. */
static int
read_output_attributes(
	struct reader *reader,
	struct lk_script_output *output)
{
	struct lk_expr *value;
	struct lk_expr **slot;
	struct token word;
	int at;
	int align;
	int subalign;
	int status;

	/* One attribute after another. */
	for (;;) {
		peek_token(reader, MODE_EXPRESSION, &word);
		status = token_is(&word, "{");
		if (status != 0)
			break;

		/* The keyword says which attribute it is. */
		at = token_is(&word, "AT");
		align = token_is(&word, "ALIGN");
		subalign = token_is(&word, "SUBALIGN");
		if (at != 0) {
			slot = &output->at;
		} else if (align != 0) {
			slot = &output->align;
		} else if (subalign != 0) {
			slot = &output->subalign;
		} else {
			fail_expected(reader, &word, "{");
			return -1;
		}
		take_token(reader, &word);

		/* Its argument. */
		status = expect_punct(reader, MODE_EXPRESSION, "(");
		if (status != 0)
			return -1;
		value = read_expression(reader);
		if (value == NULL)
			return -1;
		status = expect_punct(reader, MODE_EXPRESSION, ")");
		if (status != 0)
			return -1;
		*slot = value;
	}

	/* Succeeded: the brace is next. */
	return 0;
}

/* Reads the braces of an output section and what is between them: 0, or -1 after a diagnostic. */
static int
read_output_body(
	struct reader *reader,
	struct lk_script_output *output)
{
	struct token token;
	int status;

	/* The opening brace. */
	status = expect_punct(reader, MODE_EXPRESSION, "{");
	if (status != 0)
		return -1;

	/* One statement after another, up to the closing brace. */
	for (;;) {
		peek_token(reader, MODE_EXPRESSION, &token);
		status = token_is(&token, "}");
		if (status != 0)
			break;
		status = read_output_statement(reader, output);
		if (status != 0)
			return -1;
	}
	take_token(reader, &token);

	/* Succeeded: the body was read. */
	return 0;
}

/* Reads one statement of an output section: an assignment, PROVIDE, ASSERT, an input description or ";": 0, or -1 after a diagnostic. */
static int
read_output_statement(
	struct reader *reader,
	struct lk_script_output *output)
{
	struct token token;
	struct token word;
	struct token follower;
	enum keyword keyword;
	int keep;
	int status;

	/* A lone semicolon is allowed between statements. */
	peek_token(reader, MODE_EXPRESSION, &token);
	status = token_is(&token, ";");
	if (status != 0) {
		take_token(reader, &token);
		return 0;
	}

	/* The text ended inside the body. */
	if (token.kind == TOKEN_END) {
		fail_expected(reader, &token, "}");
		return -1;
	}

	/* An assignment is told by its operator; "*(...)" is none. */
	status = token_is_name(&token);
	if (status != 0) {
		status = starts_assignment(reader, &token);
		if (status != 0) {
			status = read_assignment(reader, &output->statements);
			return status;
		}
	}

	/* Anything else is a keyword or the file pattern of a description. */
	peek_token(reader, MODE_PATTERN, &word);
	status = token_is_name(&word);
	if (status == 0) {
		fail_expected(reader, &word, "input section");
		return -1;
	}

	/* KEEP(input) keeps the input from the removal of unused sections. */
	keep = 0;
	keyword = keyword_of(&word);
	if (keyword == KEYWORD_KEEP) {
		peek_after(reader, &word, MODE_PATTERN, &follower);
		keep = token_is(&follower, "(");
	}
	if (keep != 0) {
		take_token(reader, &word);
		status = expect_punct(reader, MODE_PATTERN, "(");
		if (status != 0)
			return -1;
		status = read_input(reader, output, 1);
		if (status != 0)
			return -1;
		status = expect_punct(reader, MODE_PATTERN, ")");
		if (status != 0)
			return -1;
		return 0;
	}

	/* PROVIDE, ASSERT or an input description. */
	switch (keyword) {
	case KEYWORD_PROVIDE:
	case KEYWORD_HIDDEN:
	case KEYWORD_PROVIDE_HIDDEN:
		status = read_provide(reader, &output->statements);
		break;
	case KEYWORD_ASSERT:
		status = read_assert(reader, &output->statements);
		break;
	default:
		status = read_input(reader, output, 0);
		break;
	}
	if (status != 0)
		return -1;

	/* Succeeded: the statement was read. */
	return 0;
}

/* Reads what follows the closing brace of an output section, the :segment and the comma: 0, or -1 after a diagnostic. */
static int
read_output_tail(
	struct reader *reader,
	struct lk_script_output *output)
{
	struct segment_use *use;
	struct token token;
	struct token name;
	int status;

	/* A memory region is not taken, before or after the segment. */
	status = read_region_refusal(reader);
	if (status != 0)
		return -1;

	/* The segment, one only. */
	peek_token(reader, MODE_EXPRESSION, &token);
	status = token_is(&token, ":");
	if (status != 0) {
		take_token(reader, &token);
		peek_token(reader, MODE_EXPRESSION, &name);
		status = token_is_name(&name);
		if (status == 0) {
			fail_expected(reader, &name, "name");
			return -1;
		}
		status = token_is(&name, "NONE");
		if (status != 0) {
			fail_unsupported(reader, name.line, ":NONE", 5U);
			return -1;
		}
		take_token(reader, &name);
		output->segment = copy_name(reader, &name);
		use = zc_vec_push(&reader->segment_uses);
		use->name = output->segment;
		use->line = name.line;

		/* A region may follow the segment too. */
		status = read_region_refusal(reader);
		if (status != 0)
			return -1;
	}

	/* A fill byte is not taken. */
	peek_token(reader, MODE_EXPRESSION, &token);
	status = token_is(&token, "=");
	if (status != 0) {
		fail_unsupported(reader, token.line, "=fill", 5U);
		return -1;
	}

	/* A comma may end the description. */
	status = token_is(&token, ",");
	if (status != 0)
		take_token(reader, &token);

	/* Succeeded: the description is complete. */
	return 0;
}

/* Refuses ">region" and "AT>region" where they can stand: 0 when there is none, or -1 after a diagnostic. */
static int
read_region_refusal(
	struct reader *reader)
{
	struct token token;
	struct token follower;
	int status;

	/* ">region" places the section in a memory region. */
	peek_token(reader, MODE_EXPRESSION, &token);
	status = token_is(&token, ">");
	if (status != 0) {
		fail_unsupported(reader, token.line, ">region", 7U);
		return -1;
	}

	/* "AT>region" places its load address in one. */
	status = token_is(&token, "AT");
	if (status != 0) {
		peek_after(reader, &token, MODE_EXPRESSION, &follower);
		status = token_is(&follower, ">");
		if (status != 0) {
			fail_unsupported(reader, token.line, "AT>", 3U);
			return -1;
		}
	}

	/* Neither is here. */
	return 0;
}

/* Reads "filepattern(patterns)" into the output section: 0, or -1 after a diagnostic. */
static int
read_input(
	struct reader *reader,
	struct lk_script_output *output,
	int keep)
{
	struct lk_statement *statement;
	struct token word;
	int status;

	/* The file pattern. */
	peek_token(reader, MODE_PATTERN, &word);
	status = token_is_name(&word);
	if (status == 0) {
		fail_expected(reader, &word, "input section");
		return -1;
	}

	/* A word of the language is not a file. */
	status = is_unsupported(reader, &word);
	if (status != 0) {
		fail_unsupported(reader, word.line, word.start, word.length);
		return -1;
	}
	status = is_in_list(&word, reserved_words, ZC_COUNTOF(reserved_words));
	if (status != 0) {
		fail_expected(reader, &word, "input section");
		return -1;
	}

	/* The "archive:member" form is not taken. */
	status = has_colon(&word);
	if (status != 0) {
		fail_unsupported(reader, word.line, word.start, word.length);
		return -1;
	}
	take_token(reader, &word);

	/* The description, listed before its patterns are read so that a failure frees it with the script. */
	statement = new_statement(reader, LK_STATEMENT_INPUT, word.line, &output->statements);
	statement->file_pattern = copy_name(reader, &word);
	statement->keep = keep;
	zc_vec_init(&statement->patterns, sizeof(struct lk_pattern));
	zc_vec_init(&statement->members, sizeof(struct lk_input_section *));

	/* The section patterns in parentheses. */
	status = expect_punct(reader, MODE_PATTERN, "(");
	if (status != 0)
		return -1;
	status = read_patterns(reader, statement);
	if (status != 0)
		return -1;

	/* Succeeded: the description is listed. */
	return 0;
}

/* Reads the section patterns of a description, the closing parenthesis included: 0, or -1 after a diagnostic. */
static int
read_patterns(
	struct reader *reader,
	struct lk_statement *statement)
{
	struct lk_pattern *pattern;
	const char **excluded;
	struct token word;
	struct token follower;
	size_t count;
	int after_excluding;
	int sorted;
	int status;

	/*
	 * EXCLUDE_FILE counts for the one pattern right after it.  The pattern
	 * after that one needs its own EXCLUDE_FILE, since the linkers differ on
	 * whether the first one reaches it.
	 */
	excluded = NULL;
	count = 0;
	after_excluding = 0;
	for (;;) {
		peek_token(reader, MODE_PATTERN, &word);
		status = token_is(&word, ")");
		if (status != 0) {
			/* An EXCLUDE_FILE left without its pattern. */
			if (excluded != NULL) {
				fail_expected(reader, &word, "name");
				return -1;
			}
			break;
		}

		/* A comma may stand between the patterns. */
		status = token_is(&word, ",");
		if (status != 0) {
			take_token(reader, &word);
			continue;
		}

		/* A pattern is a word or a string. */
		status = token_is_name(&word);
		if (status == 0) {
			fail_expected(reader, &word, ")");
			return -1;
		}

		/* The files the next pattern leaves out. */
		status = token_is(&word, "EXCLUDE_FILE");
		if (status != 0) {
			if (excluded != NULL) {
				fail_expected(reader, &word, "name");
				return -1;
			}
			take_token(reader, &word);
			status = read_excluded(reader, &excluded, &count);
			if (status != 0)
				return -1;
			after_excluding = 0;
			continue;
		}

		/* Sorting is not taken: SORT, SORT_BY_NAME and the like. */
		sorted = has_prefix(&word, "SORT");
		if (sorted != 0) {
			peek_after(reader, &word, MODE_PATTERN, &follower);
			status = token_is(&follower, "(");
			if (status != 0) {
				fail_unsupported(reader, word.line, word.start, word.length);
				return -1;
			}
		}

		/* Only one pattern takes an EXCLUDE_FILE. */
		if (excluded == NULL && after_excluding != 0) {
			fail_line(reader, word.line, "EXCLUDE_FILE takes one section pattern after it");
			return -1;
		}
		take_token(reader, &word);

		/* The pattern, which uses up its EXCLUDE_FILE. */
		pattern = zc_vec_push(&statement->patterns);
		pattern->section = copy_name(reader, &word);
		pattern->excluded = excluded;
		pattern->excluded_count = count;
		after_excluding = 0;
		if (excluded != NULL)
			after_excluding = 1;
		excluded = NULL;
		count = 0;
	}

	/* A description without any pattern takes nothing. */
	if (statement->patterns.count == 0) {
		fail_expected(reader, &word, "name");
		return -1;
	}
	take_token(reader, &word);

	/* Succeeded: the patterns are listed. */
	return 0;
}

/* Reads the file patterns of EXCLUDE_FILE, the parentheses included, into an array in the arena: 0, or -1 after a diagnostic. */
static int
read_excluded(
	struct reader *reader,
	const char ***excluded,
	size_t *count)
{
	struct zc_vec names;
	const char **slot;
	const char **array;
	struct token word;
	size_t index;
	int status;

	/* The opening parenthesis. */
	status = expect_punct(reader, MODE_PATTERN, "(");
	if (status != 0)
		return -1;

	/* The names are collected first, as their number is not known yet. */
	zc_vec_init(&names, sizeof(const char *));
	for (;;) {
		peek_token(reader, MODE_PATTERN, &word);
		status = token_is(&word, ",");
		if (status != 0) {
			take_token(reader, &word);
			continue;
		}
		status = token_is_name(&word);
		if (status == 0)
			break;

		/* The "archive:member" form is not taken here either. */
		status = has_colon(&word);
		if (status != 0) {
			zc_vec_free(&names);
			fail_unsupported(reader, word.line, word.start, word.length);
			return -1;
		}
		take_token(reader, &word);
		slot = zc_vec_push(&names);
		*slot = copy_name(reader, &word);
	}

	/* At least one name, then the closing parenthesis. */
	if (names.count == 0) {
		zc_vec_free(&names);
		fail_expected(reader, &word, "name");
		return -1;
	}
	status = expect_punct(reader, MODE_PATTERN, ")");
	if (status != 0) {
		zc_vec_free(&names);
		return -1;
	}

	/* The array the patterns share. */
	array = zc_arena_alloc(reader->arena, names.count * sizeof(*array), SCRIPT_ALIGN);
	for (index = 0; index < names.count; index++) {
		slot = zc_vec_at(&names, index);
		array[index] = *slot;
	}
	*excluded = array;
	*count = names.count;
	zc_vec_free(&names);

	/* Succeeded: the names are listed. */
	return 0;
}

/* Reads an expression, the conditional operator being the loosest: the node, or NULL after a diagnostic. */
static struct lk_expr *
read_expression(
	struct reader *reader)
{
	struct lk_expr *condition;
	struct lk_expr *chosen;
	struct lk_expr *other;
	struct token token;
	int status;

	/* The depth of the reader is bounded, so that no text overflows the stack. */
	peek_token(reader, MODE_EXPRESSION, &token);
	status = enter_nesting(reader, token.line);
	if (status != 0)
		return NULL;

	/* The condition, and the two branches of "?" which nest to the right. */
	condition = read_binary(reader, 0);
	if (condition == NULL)
		return NULL;
	peek_token(reader, MODE_EXPRESSION, &token);
	status = token_is(&token, "?");
	if (status != 0) {
		take_token(reader, &token);
		chosen = read_expression(reader);
		if (chosen == NULL)
			return NULL;
		status = expect_punct(reader, MODE_EXPRESSION, ":");
		if (status != 0)
			return NULL;
		other = read_expression(reader);
		if (other == NULL)
			return NULL;
		condition = new_node(reader, LK_EXPR_CONDITIONAL, condition->line, condition, chosen, other);
	}
	reader->nesting--;

	/* The node, or NULL after its message. */
	return condition;
}

/* Reads the operators of one precedence level and above, which group to the left: the node, or NULL after a diagnostic. */
static struct lk_expr *
read_binary(
	struct reader *reader,
	int level)
{
	struct lk_expr *left;
	struct lk_expr *right;
	struct token token;
	enum lk_operator op;
	size_t index;
	int status;

	/* Above the levels of the binary operators stand the unary ones. */
	if (level == BINARY_LEVELS) {
		left = read_unary(reader);
		return left;
	}

	/* The first operand. */
	left = read_binary(reader, level + 1);
	if (left == NULL)
		return NULL;

	/* Each operator of this level takes what is on its left and the next operand. */
	for (;;) {
		peek_token(reader, MODE_EXPRESSION, &token);
		op = LK_OP_NONE;
		for (index = 0; index < ZC_COUNTOF(binary_operators); index++) {
			if (binary_operators[index].level != level)
				continue;
			status = token_is(&token, binary_operators[index].text);
			if (status != 0)
				op = binary_operators[index].op;
		}
		if (op == LK_OP_NONE)
			break;
		take_token(reader, &token);
		right = read_binary(reader, level + 1);
		if (right == NULL)
			return NULL;
		left = new_node(reader, LK_EXPR_BINARY, left->line, left, right, NULL);
		if (left == NULL)
			return NULL;
		left->op = op;
	}

	/* The whole chain. */
	return left;
}

/* Reads the unary operators and the primary they apply to: the node, or NULL after a diagnostic. */
static struct lk_expr *
read_unary(
	struct reader *reader)
{
	struct lk_expr *operand;
	struct lk_expr *node;
	struct token token;
	enum lk_operator op;
	size_t index;
	int status;

	/* The operator, if there is one. */
	peek_token(reader, MODE_EXPRESSION, &token);
	op = LK_OP_NONE;
	for (index = 0; index < ZC_COUNTOF(unary_operators); index++) {
		status = token_is(&token, unary_operators[index].text);
		if (status != 0)
			op = unary_operators[index].op;
	}
	if (op == LK_OP_NONE) {
		node = read_primary(reader);
		return node;
	}
	take_token(reader, &token);

	/* Operators nest, so they count against the depth. */
	status = enter_nesting(reader, token.line);
	if (status != 0)
		return NULL;
	operand = read_unary(reader);
	if (operand == NULL)
		return NULL;
	reader->nesting--;

	/* The node. */
	node = new_node(reader, LK_EXPR_UNARY, token.line, operand, NULL, NULL);
	if (node == NULL)
		return NULL;
	node->op = op;
	return node;
}

/* Reads a number, a name, a function or a parenthesized expression: the node, or NULL after a diagnostic. */
static struct lk_expr *
read_primary(
	struct reader *reader)
{
	struct lk_expr *node;
	struct token token;
	int status;

	/* The first token says which kind of primary this is. */
	peek_token(reader, MODE_EXPRESSION, &token);

	/* A parenthesized expression. */
	status = token_is(&token, "(");
	if (status != 0) {
		take_token(reader, &token);
		node = read_expression(reader);
		if (node == NULL)
			return NULL;
		status = expect_punct(reader, MODE_EXPRESSION, ")");
		if (status != 0)
			return NULL;
		return node;
	}

	/* A number. */
	if (token.kind == TOKEN_NUMBER) {
		take_token(reader, &token);
		node = read_number(reader, &token);
		return node;
	}

	/* A name, which may be a function. */
	if (token.kind == TOKEN_WORD) {
		take_token(reader, &token);
		node = read_word_primary(reader, &token);
		return node;
	}

	/* A quoted name is a symbol. */
	if (token.kind == TOKEN_STRING) {
		take_token(reader, &token);
		node = new_node(reader, LK_EXPR_SYMBOL, token.line, NULL, NULL, NULL);
		if (node == NULL)
			return NULL;
		node->name = copy_name(reader, &token);
		add_name(&reader->script->referenced_names, node->name);
		return node;
	}

	/* Nothing of an expression. */
	fail_expected(reader, &token, "expression");
	return NULL;
}

/* Reads what a word taken from an expression stands for: the location counter, a function or a symbol. */
static struct lk_expr *
read_word_primary(
	struct reader *reader,
	const struct token *word)
{
	struct lk_expr *first;
	struct lk_expr *second;
	struct lk_expr *node;
	struct token follower;
	enum lk_expr_kind kind;
	size_t index;
	int opens;
	int status;

	/* The location counter and the size of the headers take no argument. */
	status = token_is(word, ".");
	if (status != 0) {
		node = new_node(reader, LK_EXPR_DOT, word->line, NULL, NULL, NULL);
		return node;
	}
	status = token_is(word, "SIZEOF_HEADERS");
	if (status != 0) {
		node = new_node(reader, LK_EXPR_SIZEOF_HEADERS, word->line, NULL, NULL, NULL);
		return node;
	}

	/* The functions of a section. */
	for (index = 0; index < ZC_COUNTOF(section_functions); index++) {
		status = token_is(word, section_functions[index].text);
		if (status != 0) {
			node = read_section_function(reader, section_functions[index].kind, word->line);
			return node;
		}
	}

	/* The functions of one or two expressions. */
	kind = LK_EXPR_SYMBOL;
	for (index = 0; index < ZC_COUNTOF(expression_functions); index++) {
		status = token_is(word, expression_functions[index].text);
		if (status != 0)
			kind = expression_functions[index].kind;
	}

	/* Any other word is a symbol, unless it is a function the linker does not take. */
	if (kind == LK_EXPR_SYMBOL) {
		peek_token(reader, MODE_EXPRESSION, &follower);
		opens = token_is(&follower, "(");
		if (opens != 0) {
			status = is_unsupported(reader, word);
			if (status != 0) {
				fail_unsupported(reader, word->line, word->start, word->length);
				return NULL;
			}
		}
		node = new_node(reader, LK_EXPR_SYMBOL, word->line, NULL, NULL, NULL);
		if (node == NULL)
			return NULL;
		node->name = copy_name(reader, word);
		add_name(&reader->script->referenced_names, node->name);
		return node;
	}

	/* The first argument. */
	status = expect_punct(reader, MODE_EXPRESSION, "(");
	if (status != 0)
		return NULL;
	first = read_expression(reader);
	if (first == NULL)
		return NULL;

	/* ALIGN may have a second one; MAX and MIN must. */
	second = NULL;
	peek_token(reader, MODE_EXPRESSION, &follower);
	status = token_is(&follower, ",");
	if (kind == LK_EXPR_MAX || kind == LK_EXPR_MIN || (kind == LK_EXPR_ALIGN && status != 0)) {
		status = expect_punct(reader, MODE_EXPRESSION, ",");
		if (status != 0)
			return NULL;
		second = read_expression(reader);
		if (second == NULL)
			return NULL;
	}
	status = expect_punct(reader, MODE_EXPRESSION, ")");
	if (status != 0)
		return NULL;

	/* "ALIGN(x)" aligns the location counter to x. */
	if (kind == LK_EXPR_ALIGN && second == NULL) {
		second = first;
		first = new_node(reader, LK_EXPR_DOT, word->line, NULL, NULL, NULL);
		if (first == NULL)
			return NULL;
	}

	/* The function. */
	node = new_node(reader, kind, word->line, first, second, NULL);
	return node;
}

/* Reads "(section)" after ADDR, LOADADDR, SIZEOF or ALIGNOF: the node, or NULL after a diagnostic. */
static struct lk_expr *
read_section_function(
	struct reader *reader,
	enum lk_expr_kind kind,
	unsigned long line)
{
	struct lk_expr *node;
	struct token name;
	int status;

	/* The parenthesis and the section. */
	status = expect_punct(reader, MODE_EXPRESSION, "(");
	if (status != 0)
		return NULL;
	peek_token(reader, MODE_EXPRESSION, &name);
	status = token_is_name(&name);
	if (status == 0) {
		fail_expected(reader, &name, "name");
		return NULL;
	}
	take_token(reader, &name);
	status = expect_punct(reader, MODE_EXPRESSION, ")");
	if (status != 0)
		return NULL;

	/* The node. */
	node = new_node(reader, kind, line, NULL, NULL, NULL);
	if (node == NULL)
		return NULL;
	node->name = copy_name(reader, &name);
	return node;
}

/* Reads a number: decimal or "0x" hexadecimal, with K or M after it for 1024 or 1024 * 1024: the node, or NULL after a diagnostic. */
static struct lk_expr *
read_number(
	struct reader *reader,
	const struct token *token)
{
	struct lk_expr *node;
	struct zc_loc loc;
	uint64_t value;
	uint64_t scale;
	uint64_t limit;
	size_t length;
	size_t index;
	unsigned base;
	int digit;
	char last;

	/* The suffix. */
	length = token->length;
	last = token->start[length - 1U];
	scale = 1U;
	if (last == 'k' || last == 'K') {
		scale = 1024U;
		length--;
	} else if (last == 'm' || last == 'M') {
		scale = 1024U * 1024U;
		length--;
	}

	/* The base. */
	base = 10U;
	index = 0;
	if (length > 2U && token->start[0] == '0' && (token->start[1] == 'x' || token->start[1] == 'X')) {
		base = 16U;
		index = 2;
	}

	/* A decimal number with a leading zero is refused: it is octal to some linkers and decimal to others. */
	if (base == 10U && length >= 2U && token->start[0] == '0') {
		digit = digit_value((unsigned char)token->start[1]);
		if (digit >= 0 && digit < 10) {
			set_location(reader, token->line, &loc);
			zc_error(reader->diag, &loc, "the number `%.*s' starts with 0", (int)token->length, token->start);
			return NULL;
		}
	}

	/* The digits; the value must fit in 64 bits. */
	value = 0;
	limit = ~(uint64_t)0;
	if (index >= length) {
		fail_expected(reader, token, "number");
		return NULL;
	}
	for (; index < length; index++) {
		digit = digit_value((unsigned char)token->start[index]);
		if (digit < 0 || (unsigned)digit >= base) {
			fail_expected(reader, token, "number");
			return NULL;
		}
		if (value > (limit - (uint64_t)digit) / base)
			break;
		value = value * base + (uint64_t)digit;
	}
	if (index < length || value > limit / scale) {
		set_location(reader, token->line, &loc);
		zc_error(reader->diag, &loc, "the number `%.*s' is too large", (int)token->length, token->start);
		return NULL;
	}

	/* The node. */
	node = new_node(reader, LK_EXPR_NUMBER, token->line, NULL, NULL, NULL);
	if (node == NULL)
		return NULL;
	node->number = value * scale;
	return node;
}

/* Makes a node with up to three operands; a tree higher than the limit is refused with NULL. */
static struct lk_expr *
new_node(
	struct reader *reader,
	enum lk_expr_kind kind,
	unsigned long line,
	struct lk_expr *a,
	struct lk_expr *b,
	struct lk_expr *c)
{
	struct lk_expr *node;
	unsigned height;

	/* The height of the tree is bounded, as the evaluator walks it by recursion. */
	height = 0;
	if (a != NULL && a->height > height)
		height = a->height;
	if (b != NULL && b->height > height)
		height = b->height;
	if (c != NULL && c->height > height)
		height = c->height;
	height++;
	if (height > LK_SCRIPT_NESTING_MAX) {
		fail_line(reader, line, "the expression is nested too deeply");
		return NULL;
	}

	/* The node. */
	node = zc_arena_alloc(reader->arena, sizeof(*node), SCRIPT_ALIGN);
	node->kind = kind;
	node->line = line;
	node->a = a;
	node->b = b;
	node->c = c;
	node->height = height;
	return node;
}

/* Makes a statement of a kind and puts it at the end of the container. */
static struct lk_statement *
new_statement(
	struct reader *reader,
	enum lk_statement_kind kind,
	unsigned long line,
	struct zc_vec *container)
{
	struct lk_statement *statement;
	struct lk_statement **slot;

	/* The statement. */
	statement = zc_arena_alloc(reader->arena, sizeof(*statement), SCRIPT_ALIGN);
	statement->kind = kind;
	statement->line = line;

	/* Its place in the order. */
	slot = zc_vec_push(container);
	*slot = statement;
	return statement;
}

/* Puts a name into a list of names unless it is there already. */
static void
add_name(
	struct zc_vec *names,
	const char *name)
{
	const char **slot;
	int listed;

	/* Each name is listed once. */
	listed = has_name(names, name);
	if (listed != 0)
		return;

	/* The name is new. */
	slot = zc_vec_push(names);
	*slot = name;
}

/* Tells whether a list of names holds name: 1 or 0. */
static int
has_name(
	const struct zc_vec *names,
	const char *name)
{
	const char *const *slot;
	size_t index;
	int same;

	/* A script has few names. */
	for (index = 0; index < names->count; index++) {
		slot = zc_vec_at(names, index);
		same = strcmp(*slot, name);
		if (same == 0)
			return 1;
	}

	/* The name is not listed. */
	return 0;
}

/* Copies a token's text into the arena, ended by a NUL, and returns the copy. */
static const char *
copy_name(
	struct reader *reader,
	const struct token *token)
{
	const char *copy;

	/* The bytes of the token, without the quotes of a string. */
	copy = zc_arena_strndup(reader->arena, token->start, token->length);
	return copy;
}

/* Counts one more level of nesting: 0, or -1 after a diagnostic when the limit is passed. */
static int
enter_nesting(
	struct reader *reader,
	unsigned long line)
{
	/* The limit keeps the reader's recursion within the stack. */
	if (reader->nesting >= LK_SCRIPT_NESTING_MAX) {
		fail_line(reader, line, "the expression is nested too deeply");
		return -1;
	}
	reader->nesting++;

	/* Succeeded: the level is counted. */
	return 0;
}

/* Scans the token that starts at cursor, after blanks and comments; nothing is reported. */
static void
scan_token(
	const char *cursor,
	const char *end,
	unsigned long line,
	enum lex_mode mode,
	struct token *token)
{
	unsigned long comment_line;
	int status;

	/* The token starts empty. */
	token->kind = TOKEN_BAD;
	token->problem = PROBLEM_NONE;
	token->byte = 0;
	token->length = 0;

	/* What separates tokens is skipped. */
	status = skip_blanks(&cursor, end, &line, &comment_line);
	if (status != 0) {
		token->problem = PROBLEM_COMMENT;
		token->start = end;
		token->line = comment_line;
		token->next = end;
		token->next_line = line;
		return;
	}

	/* The token starts here. */
	token->start = cursor;
	token->line = line;
	token->next = cursor;
	token->next_line = line;
	if (cursor == end) {
		token->kind = TOKEN_END;
		return;
	}

	/* A string stays on one line. */
	if (*cursor == '"') {
		cursor++;
		token->start = cursor;
		while (cursor != end && *cursor != '"' && *cursor != '\n' && *cursor != '\0')
			cursor++;
		token->length = (size_t)(cursor - token->start);
		if (cursor != end && *cursor == '"') {
			token->kind = TOKEN_STRING;
			token->next = cursor + 1;
		} else {
			token->problem = PROBLEM_STRING;
			if (cursor != end && *cursor == '\0') {
				token->problem = PROBLEM_CHARACTER;
				token->byte = 0;
			}
			token->next = cursor;
		}
		return;
	}

	/* The rest depends on how words are split. */
	if (mode == MODE_PATTERN)
		scan_pattern(end, token);
	else
		scan_expression(end, mode, token);
}

/* Skips blanks and comments from *cursor, counting lines: 0, or -1 with the line a comment that never ends began on. */
static int
skip_blanks(
	const char **cursor,
	const char *end,
	unsigned long *line,
	unsigned long *comment_line)
{
	const char *here;
	int closed;

	/* Spaces and comments follow each other in any order. */
	here = *cursor;
	for (;;) {
		if (here == end)
			break;
		if (*here == '\n') {
			(*line)++;
			here++;
		} else if (*here == ' ' || *here == '\t' || *here == '\r' || *here == '\f' || *here == '\v') {
			here++;
		} else if (end - here >= 2 && here[0] == '/' && here[1] == '*') {
			*comment_line = *line;
			here += 2;
			closed = 0;
			while (end - here >= 2) {
				if (here[0] == '*' && here[1] == '/') {
					closed = 1;
					here += 2;
					break;
				}
				if (*here == '\n')
					(*line)++;
				here++;
			}
			if (closed == 0) {
				*cursor = end;
				return -1;
			}
		} else {
			break;
		}
	}
	*cursor = here;

	/* Succeeded: a token or the end is next. */
	return 0;
}

/* Scans a token of a pattern: a mark or a word of any other characters. */
static void
scan_pattern(
	const char *end,
	struct token *token)
{
	const char *cursor;
	unsigned char letter;
	int status;

	cursor = token->start;
	letter = (unsigned char)*cursor;

	/* The marks. */
	if (letter == '(' || letter == ')' || letter == '{' || letter == '}' || letter == ';' || letter == ',') {
		token->kind = TOKEN_PUNCT;
		token->length = 1;
		token->next = cursor + 1;
		return;
	}

	/* A byte that no word can hold. */
	status = is_pattern_char(letter);
	if (status == 0) {
		token->problem = PROBLEM_CHARACTER;
		token->byte = letter;
		return;
	}

	/* The word runs to the next blank or mark. */
	while (cursor != end) {
		status = is_pattern_char((unsigned char)*cursor);
		if (status == 0)
			break;
		cursor++;
	}
	token->kind = TOKEN_WORD;
	token->length = (size_t)(cursor - token->start);
	token->next = cursor;
}

/* Scans a token outside patterns: a name, a number or an operator. */
static void
scan_expression(
	const char *end,
	enum lex_mode mode,
	struct token *token)
{
	const char *cursor;
	unsigned char letter;
	size_t index;
	size_t length;
	size_t left;
	int status;

	cursor = token->start;
	letter = (unsigned char)*cursor;
	left = (size_t)(end - cursor);

	/* "/DISCARD/" is one word where a statement of SECTIONS starts. */
	if (mode == MODE_STATEMENT && left >= 9U) {
		status = memcmp(cursor, "/DISCARD/", 9U);
		if (status == 0) {
			token->kind = TOKEN_WORD;
			token->length = 9;
			token->next = cursor + 9;
			return;
		}
	}

	/* A name, or a run that starts with a digit and is checked later as a number. */
	status = is_name_start(letter);
	if (status != 0 || (letter >= '0' && letter <= '9')) {
		token->kind = TOKEN_WORD;
		if (letter >= '0' && letter <= '9')
			token->kind = TOKEN_NUMBER;
		while (cursor != end) {
			status = is_name_char((unsigned char)*cursor);
			if (status == 0)
				break;
			cursor++;
		}
		token->length = (size_t)(cursor - token->start);
		token->next = cursor;
		return;
	}

	/* The longest operator or mark that matches. */
	for (index = 0; index < ZC_COUNTOF(punctuation); index++) {
		length = strlen(punctuation[index]);
		if (length > left)
			continue;
		status = memcmp(cursor, punctuation[index], length);
		if (status != 0)
			continue;
		token->kind = TOKEN_PUNCT;
		token->length = length;
		token->next = cursor + length;
		return;
	}

	/* No token starts here. */
	token->problem = PROBLEM_CHARACTER;
	token->byte = letter;
}

/* Tells whether a byte can be in a pattern word: 1 or 0. */
static int
is_pattern_char(
	unsigned char letter)
{
	/* Blanks, control bytes and the marks end a word. */
	if (letter <= ' ' || letter == 0x7fU)
		return 0;
	if (letter == '(' || letter == ')' || letter == '{' || letter == '}' || letter == ';' || letter == ',' || letter == '"')
		return 0;

	/* Anything else can be in one. */
	return 1;
}

/* Tells whether a byte can start a name outside patterns: 1 or 0. */
static int
is_name_start(
	unsigned char letter)
{
	/* The characters of C names, and "." and "$". */
	if ((letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z'))
		return 1;
	if (letter == '_' || letter == '.' || letter == '$')
		return 1;

	/* Not a name. */
	return 0;
}

/* Tells whether a byte can be in a name outside patterns: 1 or 0. */
static int
is_name_char(
	unsigned char letter)
{
	int status;

	/* What can start one, and the digits. */
	status = is_name_start(letter);
	if (status != 0)
		return 1;
	if (letter >= '0' && letter <= '9')
		return 1;

	/* The name ends. */
	return 0;
}

/* Returns the value of a hexadecimal digit, or -1 when the byte is none. */
static int
digit_value(
	unsigned char letter)
{
	/* The three ranges of digits. */
	if (letter >= '0' && letter <= '9')
		return letter - '0';
	if (letter >= 'a' && letter <= 'f')
		return letter - 'a' + 10;
	if (letter >= 'A' && letter <= 'F')
		return letter - 'A' + 10;

	/* No digit. */
	return -1;
}

/* Looks at the next token without taking it. */
static void
peek_token(
	const struct reader *reader,
	enum lex_mode mode,
	struct token *token)
{
	/* The text starts at the cursor. */
	scan_token(reader->cursor, reader->end, reader->line, mode, token);
}

/* Looks at the token after another one that was looked at, without taking either. */
static void
peek_after(
	const struct reader *reader,
	const struct token *prior,
	enum lex_mode mode,
	struct token *token)
{
	/* The text goes on where the prior token ended. */
	scan_token(prior->next, reader->end, prior->next_line, mode, token);
}

/* Takes a token that was looked at. */
static void
take_token(
	struct reader *reader,
	const struct token *token)
{
	/* The cursor moves past it. */
	reader->cursor = token->next;
	reader->line = token->next_line;
}

/* Takes the next token if it is exactly this mark or word: 0, or -1 after a diagnostic. */
static int
expect_punct(
	struct reader *reader,
	enum lex_mode mode,
	const char *text)
{
	struct token token;
	int status;

	/* The token must be the expected one. */
	peek_token(reader, mode, &token);
	status = token_is(&token, text);
	if (status == 0) {
		fail_expected(reader, &token, text);
		return -1;
	}
	take_token(reader, &token);

	/* Succeeded: it was there. */
	return 0;
}

/* Tells whether a token is a word or a mark of exactly this text, a quoted string never: 1 or 0. */
static int
token_is(
	const struct token *token,
	const char *text)
{
	size_t length;
	int status;

	/* Only words and marks are compared. */
	if (token->kind != TOKEN_WORD && token->kind != TOKEN_PUNCT)
		return 0;

	/* The length, then the bytes. */
	length = strlen(text);
	if (token->length != length)
		return 0;
	status = memcmp(token->start, text, length);
	if (status != 0)
		return 0;

	/* The same text. */
	return 1;
}

/* Tells whether a token can be a name: a word or a string: 1 or 0. */
static int
token_is_name(
	const struct token *token)
{
	/* A name is written bare or in quotes. */
	if (token->kind == TOKEN_WORD)
		return 1;
	if (token->kind == TOKEN_STRING)
		return 1;

	/* Not a name. */
	return 0;
}

/* Tells whether a name holds a ':', which the "archive:member" form writes: 1 or 0. */
static int
has_colon(
	const struct token *token)
{
	const char *found;

	/* Looks through the bytes of the name. */
	found = memchr(token->start, ':', token->length);
	if (found == NULL)
		return 0;

	/* It does. */
	return 1;
}

/* Tells whether a token is the quoted string ".", which would look like the location counter as a name: 1 or 0. */
static int
is_quoted_dot(
	const struct token *token)
{
	/* A string of the one byte. */
	if (token->kind != TOKEN_STRING || token->length != 1U)
		return 0;
	if (token->start[0] != '.')
		return 0;

	/* It is. */
	return 1;
}

/* Tells whether an assignment operator follows the name: 1 or 0. */
static int
starts_assignment(
	const struct reader *reader,
	const struct token *name)
{
	struct token operator;
	size_t index;
	int status;

	/* The token after the name. */
	peek_after(reader, name, MODE_EXPRESSION, &operator);
	for (index = 0; index < ZC_COUNTOF(assignment_operators); index++) {
		status = token_is(&operator, assignment_operators[index].text);
		if (status != 0)
			return 1;
	}

	/* No assignment. */
	return 0;
}

/* Tells whether a word is one of the constructs the linker does not take: 1 or 0.  SORT... and DATA_SEGMENT_... count only before "(". */
static int
is_unsupported(
	const struct reader *reader,
	const struct token *token)
{
	struct token follower;
	int sorting;
	int segment;
	int called;
	int listed;

	/* A string is a name, never a construct. */
	if (token->kind != TOKEN_WORD)
		return 0;

	/* The words of the list. */
	listed = is_in_list(token, unsupported_words, ZC_COUNTOF(unsupported_words));
	if (listed != 0)
		return 1;

	/* The two families of words. */
	sorting = has_prefix(token, "SORT");
	segment = has_prefix(token, "DATA_SEGMENT_");
	if (sorting == 0 && segment == 0)
		return 0;

	/* They are constructs when they are called. */
	peek_after(reader, token, MODE_PATTERN, &follower);
	called = token_is(&follower, "(");
	return called;
}

/* Tells whether a word begins with this text: 1 or 0. */
static int
has_prefix(
	const struct token *token,
	const char *prefix)
{
	size_t length;
	int differs;

	/* Only a bare word can. */
	if (token->kind != TOKEN_WORD)
		return 0;
	length = strlen(prefix);
	if (token->length < length)
		return 0;
	differs = memcmp(token->start, prefix, length);
	if (differs != 0)
		return 0;

	/* It does. */
	return 1;
}

/* Returns the keyword a token is, or KEYWORD_NONE. */
static enum keyword
keyword_of(
	const struct token *token)
{
	size_t index;
	int status;

	/* Compares with each keyword. */
	for (index = 0; index < ZC_COUNTOF(keyword_words); index++) {
		status = token_is(token, keyword_words[index].text);
		if (status != 0)
			return keyword_words[index].keyword;
	}

	/* A name of no keyword. */
	return KEYWORD_NONE;
}

/* Tells whether a token is one of the words of a list: 1 or 0. */
static int
is_in_list(
	const struct token *token,
	const char *const *list,
	size_t count)
{
	size_t index;
	int status;

	/* Compares each word of the list. */
	for (index = 0; index < count; index++) {
		status = token_is(token, list[index]);
		if (status != 0)
			return 1;
	}

	/* Not in the list. */
	return 0;
}

/* Puts the script's path and a line into the location of a message. */
static void
set_location(
	const struct reader *reader,
	unsigned long line,
	struct zc_loc *loc)
{
	/* The column is not tracked. */
	loc->file = reader->path;
	loc->line = line;
	loc->column = 0;
}

/* Reports that something else was expected than the token, or why the token is bad. */
static void
fail_expected(
	const struct reader *reader,
	const struct token *token,
	const char *expected)
{
	struct zc_loc loc;
	size_t shown;

	set_location(reader, token->line, &loc);

	/* A token that could not be scanned says why. */
	if (token->kind == TOKEN_BAD) {
		if (token->problem == PROBLEM_COMMENT)
			zc_error(reader->diag, &loc, "unterminated comment");
		else if (token->problem == PROBLEM_STRING)
			zc_error(reader->diag, &loc, "unterminated string");
		else
			zc_error(reader->diag, &loc, "unexpected character 0x%02x", (unsigned)token->byte);
		return;
	}

	/* The end of the text has no text to show. */
	if (token->kind == TOKEN_END) {
		zc_error(reader->diag, &loc, "expected `%s', got `end of file'", expected);
		return;
	}

	/* Otherwise the token is shown, cut short when it is very long. */
	shown = token->length;
	if (shown > TOKEN_SHOWN_MAX)
		shown = TOKEN_SHOWN_MAX;
	zc_error(reader->diag, &loc, "expected `%s', got `%.*s'", expected, (int)shown, token->start);
}

/* Reports a construct of the script language the linker does not take. */
static void
fail_unsupported(
	const struct reader *reader,
	unsigned long line,
	const char *text,
	size_t length)
{
	struct zc_loc loc;

	/* The construct is shown, cut short when it is very long. */
	if (length > TOKEN_SHOWN_MAX)
		length = TOKEN_SHOWN_MAX;
	set_location(reader, line, &loc);
	zc_error(reader->diag, &loc, "`%.*s' in a linker script is not supported", (int)length, text);
}

/* Reports an error of a line with a fixed message. */
static void
fail_line(
	const struct reader *reader,
	unsigned long line,
	const char *message)
{
	struct zc_loc loc;

	set_location(reader, line, &loc);
	zc_error(reader->diag, &loc, "%s", message);
}

/* Reports an error of a line whose message holds a name. */
static void
fail_name(
	const struct reader *reader,
	unsigned long line,
	const char *before,
	const char *name,
	const char *after)
{
	struct zc_loc loc;

	set_location(reader, line, &loc);
	zc_error(reader->diag, &loc, "%s%s%s", before, name, after);
}
