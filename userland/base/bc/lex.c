/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tokens of bc (POSIX XCU bc): numbers of the digits 0-9 and A-F,
 * names that start with a lower case letter, strings, the operators,
 * comments, and a backslash before a newline, which is read as nothing but
 * inside a string.
 */

#include "userland/base/bc/lex.h"

#include <stdlib.h>
#include <string.h>

/* The names with a meaning of their own, and their tokens. */
static const struct {
	const char *name;
	enum bc_token kind;
} keywords[] = {
	{ "scale", BC_TOKEN_SCALE },
	{ "ibase", BC_TOKEN_IBASE },
	{ "obase", BC_TOKEN_OBASE },
	{ "length", BC_TOKEN_LENGTH },
	{ "sqrt", BC_TOKEN_SQRT },
	{ "quit", BC_TOKEN_QUIT },
	{ "if", BC_TOKEN_IF },
	{ "else", BC_TOKEN_ELSE },
	{ "while", BC_TOKEN_WHILE },
	{ "for", BC_TOKEN_FOR },
	{ "break", BC_TOKEN_BREAK },
	{ "continue", BC_TOKEN_CONTINUE },
	{ "define", BC_TOKEN_DEFINE },
	{ "return", BC_TOKEN_RETURN },
	{ "auto", BC_TOKEN_AUTO }
};

static int read_character(struct bc_lexer *lexer);
static void give_back(struct bc_lexer *lexer, int character);
static int collect(struct bc_lexer *lexer, int character);
static void read_token(struct bc_lexer *lexer);
static int skip_comment(struct bc_lexer *lexer);
static void read_number(struct bc_lexer *lexer, int character);
static void read_name(struct bc_lexer *lexer, int character);
static void read_string(struct bc_lexer *lexer);
static void read_operator(struct bc_lexer *lexer, int character);
static int follows(struct bc_lexer *lexer, int wanted);
static int is_digit(int character);

/*
 * Starts reading a source.
 */
void
bc_lexer_init(
	struct bc_lexer *lexer,
	FILE *stream,
	const char *name)
{
	/* Nothing read yet, from the first line. */
	memset(lexer, 0, sizeof(*lexer));
	lexer->stream = stream;
	lexer->name = name;
	lexer->line = 1;
}

/*
 * Frees what a lexer holds; the stream stays the caller's.
 */
void
bc_lexer_free(
	struct bc_lexer *lexer)
{
	/* The text of the last token. */
	free(lexer->text);
	lexer->text = NULL;
	lexer->capacity = 0;
}

/*
 * Returns the token at hand, reading it when there is none.
 */
enum bc_token
bc_lexer_peek(
	struct bc_lexer *lexer)
{
	/* Read it once. */
	if (!lexer->present) {
		read_token(lexer);
		lexer->present = 1;
	}

	/* Succeeded: the token. */
	return lexer->kind;
}

/*
 * Takes the token at hand, so that the next peek reads another.
 */
void
bc_lexer_take(
	struct bc_lexer *lexer)
{
	/* The end stays at hand. */
	if (lexer->present && lexer->kind != BC_TOKEN_END)
		lexer->present = 0;
}

/* Reads a character, a backslash and newline before it left out. */
static int
read_character(
	struct bc_lexer *lexer)
{
	int character;
	int following;

	/* A character given back comes first. */
	if (lexer->held_count != 0) {
		lexer->held_count--;
		return lexer->held[lexer->held_count];
	}

	/* A backslash at the end of a line joins it to the next. */
	for (;;) {
		character = getc(lexer->stream);
		if (character != '\\')
			break;
		following = getc(lexer->stream);
		if (following != '\n') {
			give_back(lexer, following);
			break;
		}
		lexer->line++;
	}

	/* Succeeded: the character, or EOF. */
	return character;
}

/* Gives back a character to be read again; EOF is read again by itself. */
static void
give_back(
	struct bc_lexer *lexer,
	int character)
{
	/* The end needs no keeping. */
	if (character == EOF)
		return;
	lexer->held[lexer->held_count] = character;
	lexer->held_count++;
}

/* Adds a character to the text of the token; -1 without memory. */
static int
collect(
	struct bc_lexer *lexer,
	int character)
{
	size_t capacity;
	char *text;

	/* Room for it and the NUL. */
	if (lexer->length + 2U > lexer->capacity) {
		capacity = lexer->capacity * 2U + 32U;
		text = realloc(lexer->text, capacity);
		if (text == NULL) {
			lexer->failed = 1;
			return -1;
		}
		lexer->text = text;
		lexer->capacity = capacity;
	}

	/* Succeeded: the character. */
	lexer->text[lexer->length] = (char)character;
	lexer->length++;
	lexer->text[lexer->length] = '\0';
	return 0;
}

/* Reads the next token. */
static void
read_token(
	struct bc_lexer *lexer)
{
	int character;
	int comment;
	int unclosed;

	/* Spaces and comments are between tokens. */
	lexer->length = 0;
	for (;;) {
		character = read_character(lexer);
		if (character == ' ' || character == '\t' || character == '\r')
			continue;

		/* A comment to the end of the line, the newline kept. */
		if (character == '#') {
			do {
				character = read_character(lexer);
			} while (character != '\n' && character != EOF);
		}

		/* A comment between its marks. */
		if (character == '/') {
			comment = follows(lexer, '*');
			if (comment) {
				unclosed = skip_comment(lexer);
				if (!unclosed)
					continue;
				lexer->token_line = lexer->line;
				lexer->kind = BC_TOKEN_ERROR;
				return;
			}
		}
		break;
	}

	/* The line the token is on, before a newline moves to the next. */
	lexer->token_line = lexer->line;

	/* The end of the source. */
	if (character == EOF) {
		lexer->kind = BC_TOKEN_END;
		return;
	}

	/* The end of a line. */
	if (character == '\n') {
		lexer->line++;
		lexer->kind = BC_TOKEN_NEWLINE;
		return;
	}

	/* A number, a name, a string, or else an operator. */
	if (is_digit(character) || character == '.')
		read_number(lexer, character);
	else if (character >= 'a' && character <= 'z')
		read_name(lexer, character);
	else if (character == '"')
		read_string(lexer);
	else
		read_operator(lexer, character);
}

/* Skips a comment after its opening mark; -1 when the source ends in it. */
static int
skip_comment(
	struct bc_lexer *lexer)
{
	int character;
	int closed;

	/* Each character until the closing mark. */
	for (;;) {
		character = read_character(lexer);
		if (character == EOF)
			return -1;
		if (character == '\n')
			lexer->line++;
		if (character != '*')
			continue;
		closed = follows(lexer, '/');
		if (closed)
			break;
	}

	/* Succeeded: past the comment. */
	return 0;
}

/* Reads a number: digits and at most one point, with a digit in them. */
static void
read_number(
	struct bc_lexer *lexer,
	int character)
{
	size_t points;
	size_t digits;
	int digit;
	int status;

	/* The digits and points that follow each other. */
	points = 0;
	digits = 0;
	digit = is_digit(character);
	while (digit || character == '.') {
		if (digit)
			digits++;
		else
			points++;
		status = collect(lexer, character);
		if (status != 0)
			break;
		character = read_character(lexer);
		digit = is_digit(character);
	}
	give_back(lexer, character);

	/* A point alone, or two points, is no number. */
	lexer->kind = BC_TOKEN_NUMBER;
	if (points > 1U || digits == 0 || lexer->failed)
		lexer->kind = BC_TOKEN_ERROR;
}

/* Reads a name, and finds whether it has a meaning of its own. */
static void
read_name(
	struct bc_lexer *lexer,
	int character)
{
	size_t index;
	int compare;
	int status;

	/* Lower case letters, digits and underscores. */
	while ((character >= 'a' && character <= 'z') ||
	       (character >= '0' && character <= '9') ||
	       character == '_') {
		status = collect(lexer, character);
		if (status != 0)
			break;
		character = read_character(lexer);
	}
	give_back(lexer, character);
	if (lexer->failed) {
		lexer->kind = BC_TOKEN_ERROR;
		return;
	}

	/* A keyword, or else a name of the program's. */
	for (index = 0; index < sizeof(keywords) / sizeof(keywords[0]); index++) {
		compare = strcmp(lexer->text, keywords[index].name);
		if (compare == 0) {
			lexer->kind = keywords[index].kind;
			return;
		}
	}
	lexer->kind = BC_TOKEN_NAME;
}

/* Reads a string after its opening quote: every character to the next quote. */
static void
read_string(
	struct bc_lexer *lexer)
{
	int character;
	int status;

	/* The characters as they are, backslashes and newlines too. */
	for (;;) {
		character = getc(lexer->stream);
		if (character == '"')
			break;
		if (character == EOF) {
			lexer->kind = BC_TOKEN_ERROR;
			return;
		}
		if (character == '\n')
			lexer->line++;
		status = collect(lexer, character);
		if (status != 0) {
			lexer->kind = BC_TOKEN_ERROR;
			return;
		}
	}

	/* An empty one needs its text as well. */
	status = collect(lexer, '\0');
	if (status != 0) {
		lexer->kind = BC_TOKEN_ERROR;
		return;
	}
	lexer->length--;
	lexer->kind = BC_TOKEN_STRING;
}

/* Reads an operator or a punctuation mark. */
static void
read_operator(
	struct bc_lexer *lexer,
	int character)
{
	int followed;

	/* Each operator, with = or a second sign that may follow. */
	lexer->operation = BC_ASSIGN;
	switch (character) {
	case ';':
		lexer->kind = BC_TOKEN_SEMICOLON;
		return;
	case '(':
		lexer->kind = BC_TOKEN_LEFT;
		return;
	case ')':
		lexer->kind = BC_TOKEN_RIGHT;
		return;
	case '{':
		lexer->kind = BC_TOKEN_LEFT_BRACE;
		return;
	case '}':
		lexer->kind = BC_TOKEN_RIGHT_BRACE;
		return;
	case '[':
		lexer->kind = BC_TOKEN_LEFT_BRACKET;
		return;
	case ']':
		lexer->kind = BC_TOKEN_RIGHT_BRACKET;
		return;
	case ',':
		lexer->kind = BC_TOKEN_COMMA;
		return;
	case '+':
		followed = follows(lexer, '+');
		if (followed) {
			lexer->kind = BC_TOKEN_INCREMENT;
			return;
		}
		lexer->kind = BC_TOKEN_PLUS;
		lexer->operation = BC_ADD;
		break;
	case '-':
		followed = follows(lexer, '-');
		if (followed) {
			lexer->kind = BC_TOKEN_DECREMENT;
			return;
		}
		lexer->kind = BC_TOKEN_MINUS;
		lexer->operation = BC_SUBTRACT;
		break;
	case '*':
		lexer->kind = BC_TOKEN_STAR;
		lexer->operation = BC_MULTIPLY;
		break;
	case '/':
		lexer->kind = BC_TOKEN_SLASH;
		lexer->operation = BC_DIVIDE;
		break;
	case '%':
		lexer->kind = BC_TOKEN_PERCENT;
		lexer->operation = BC_REMAINDER;
		break;
	case '^':
		lexer->kind = BC_TOKEN_CARET;
		lexer->operation = BC_POWER;
		break;
	case '=':
		followed = follows(lexer, '=');
		lexer->kind = BC_TOKEN_ASSIGN;
		if (followed) {
			lexer->kind = BC_TOKEN_RELATION;
			lexer->operation = BC_EQUAL;
		}
		return;
	case '<':
		followed = follows(lexer, '=');
		lexer->kind = BC_TOKEN_RELATION;
		lexer->operation = BC_LESS;
		if (followed)
			lexer->operation = BC_LESS_EQUAL;
		return;
	case '>':
		followed = follows(lexer, '=');
		lexer->kind = BC_TOKEN_RELATION;
		lexer->operation = BC_GREATER;
		if (followed)
			lexer->operation = BC_GREATER_EQUAL;
		return;
	case '!':
		followed = follows(lexer, '=');
		lexer->kind = BC_TOKEN_ERROR;
		if (followed) {
			lexer->kind = BC_TOKEN_RELATION;
			lexer->operation = BC_NOT_EQUAL;
		}
		return;
	default:
		lexer->kind = BC_TOKEN_ERROR;
		return;
	}

	/* op= assigns the result of op. */
	followed = follows(lexer, '=');
	if (followed)
		lexer->kind = BC_TOKEN_ASSIGN;
}

/* Takes the next character when it is the wanted one. */
static int
follows(
	struct bc_lexer *lexer,
	int wanted)
{
	int character;

	/* Another character stays to be read. */
	character = read_character(lexer);
	if (character != wanted) {
		give_back(lexer, character);
		return 0;
	}

	/* Succeeded: taken. */
	return 1;
}

/* Returns whether a character is a digit of a number. */
static int
is_digit(
	int character)
{
	/* 0 to 9 and A to F. */
	if (character >= '0' && character <= '9')
		return 1;
	if (character >= 'A' && character <= 'F')
		return 1;
	return 0;
}
