/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tokenizer of one assembly statement: names, numbers in every base
 * the syntax allows, numeric local label references ("1b", "2f"), quoted
 * strings with escapes, and punctuators.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"

/* Punctuator characters of a statement; "<<" and ">>" are read as two characters. */
#define AS_PUNCT_CHARS "+-*/%(),:$@<>&|^~!=[]#{}"

/* Character class bits of as_char_class. */
#define AS_CHAR_DIGIT		0x01U	/* '0' to '9' */
#define AS_CHAR_NAME_START	0x08U	/* may begin a name: letters, '_', '.' and the bytes 0x80 to 0xFF */
#define AS_CHAR_NAME		0x10U	/* may continue a name: those and digits and '$' */
#define AS_CHAR_SPACE		0x20U	/* a space or a tab */

static unsigned as_char_class(int c);
static unsigned as_digit_value(int c);
static size_t as_integer_suffix(const char *text, size_t start, size_t end);
static int as_lex_scan(struct as_lexer *lex, struct as_token *token);
static int as_lex_number(struct as_lexer *lex, struct as_token *token);
static int as_lex_string(struct as_lexer *lex, struct as_token *token);
static void as_lex_name(struct as_lexer *lex, struct as_token *token);
static void as_lex_punct(struct as_lexer *lex, struct as_token *token);
static int as_lex_pair(int c, int next_c);
static void as_lex_skip_space(struct as_lexer *lex);

/*
 * Starts a cursor over one statement of length bytes at text.
 */
void
as_lex_init(
	struct as_lexer *lex,
	const char *text,
	size_t length,
	const struct zc_loc *loc,
	struct zc_diag *diag)
{
	/* Points the cursor at the start of the statement. */
	lex->text = text;
	lex->length = length;
	lex->position = 0;
	lex->loc = *loc;
	lex->diag = diag;

	/* Starts without a token read ahead and without a decoded string. */
	memset(&lex->peeked, 0, sizeof(lex->peeked));
	lex->has_peeked = 0;
	lex->string_buffer = NULL;
}

/*
 * Frees the string a cursor decoded last.
 */
void
as_lex_free(
	struct as_lexer *lex)
{
	/* Releases the decoded bytes of the last string token. */
	free(lex->string_buffer);
	lex->string_buffer = NULL;
	lex->peeked.string = NULL;
}

/*
 * 0, or -1 after a diagnostic (bad number, bad escape).
 */
int
as_lex_next(
	struct as_lexer *lex,
	struct as_token *token)
{
	int status;

	/* Hands out the token a peek has already read. */
	if (lex->has_peeked) {
		*token = lex->peeked;
		lex->has_peeked = 0;
		return 0;
	}

	/* Reads the next token from the text. */
	status = as_lex_scan(lex, token);
	if (status != 0)
		return -1;

	/* Succeeded: the token was read and consumed. */
	return 0;
}

/*
 * Reads the next token without consuming it: 0, or -1 after a diagnostic.
 */
int
as_lex_peek(
	struct as_lexer *lex,
	struct as_token *token)
{
	int status;

	/* Reads the token ahead once and remembers it. */
	if (!lex->has_peeked) {
		status = as_lex_scan(lex, &lex->peeked);
		if (status != 0)
			return -1;
		lex->has_peeked = 1;
	}

	/* Succeeded: shows the remembered token. */
	*token = lex->peeked;
	return 0;
}

/*
 * 1 and consumes when the next token is that punctuator.
 */
int
as_lex_accept(
	struct as_lexer *lex,
	int punct)
{
	struct as_token token;
	int status;

	/* Looks at the next token; a bad token is not the punctuator. */
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return 0;

	/* Leaves any other kind of token where it is. */
	if (token.kind != AS_TOK_PUNCT)
		return 0;

	/* Leaves another punctuator where it is. */
	if (token.punct != punct)
		return 0;

	/* Succeeded: consumes the punctuator. */
	lex->has_peeked = 0;
	return 1;
}

/*
 * 1 when only AS_TOK_END remains.
 */
int
as_lex_at_end(
	struct as_lexer *lex)
{
	struct as_token token;
	int status;

	/* Looks at the next token; a bad token means the statement goes on. */
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return 0;

	/* Reports whether nothing but the end is left. */
	if (token.kind == AS_TOK_END)
		return 1;

	return 0;
}

/* Returns the class bits of a character: digits, name characters and spaces. */
static unsigned
as_char_class(
	int c)
{
	unsigned class_bits;

	class_bits = 0;

	/* A decimal digit continues a name. */
	if (c >= '0' && c <= '9') {
		class_bits |= AS_CHAR_DIGIT;
		class_bits |= AS_CHAR_NAME;
	}

	/* Letters, '_' and '.' begin a name and continue it. */
	if (c >= 'a' && c <= 'z')
		class_bits |= AS_CHAR_NAME_START | AS_CHAR_NAME;
	if (c >= 'A' && c <= 'Z')
		class_bits |= AS_CHAR_NAME_START | AS_CHAR_NAME;
	if (c == '_' || c == '.')
		class_bits |= AS_CHAR_NAME_START | AS_CHAR_NAME;

	/* The bytes of a UTF-8 sequence, which spell a character of a name, begin and continue a name. */
	if (c >= 0x80 && c <= 0xFF)
		class_bits |= AS_CHAR_NAME_START | AS_CHAR_NAME;

	/* '$' continues a name but cannot begin one (it marks x86_64 immediates). */
	if (c == '$')
		class_bits |= AS_CHAR_NAME;

	/* Spaces and tabs separate tokens. */
	if (c == ' ' || c == '\t')
		class_bits |= AS_CHAR_SPACE;

	/* Succeeded: the class of the character. */
	return class_bits;
}

/* Reads the next token at the cursor: 0, or -1 after a diagnostic. */
static int
as_lex_scan(
	struct as_lexer *lex,
	struct as_token *token)
{
	const char *found;
	unsigned class_bits;
	int c;
	int status;

	/* Frees the string of the token before, which ends its life here. */
	free(lex->string_buffer);
	lex->string_buffer = NULL;

	/* Starts from an empty token, so no field is stale. */
	memset(token, 0, sizeof(*token));
	token->kind = AS_TOK_END;

	/* Skips the white space before the token. */
	as_lex_skip_space(lex);

	/* Reports the end of the statement. */
	if (lex->position >= lex->length) {
		token->text = lex->text + lex->length;
		return 0;
	}

	/* Records the column of the token for messages. */
	lex->loc.column = (unsigned long)lex->position + 1;

	/* Chooses the kind of token from its first character. */
	c = (unsigned char)lex->text[lex->position];
	class_bits = as_char_class(c);
	status = 0;
	if ((class_bits & AS_CHAR_DIGIT) != 0) {
		status = as_lex_number(lex, token);
	} else if (c == '"') {
		status = as_lex_string(lex, token);
	} else if ((class_bits & AS_CHAR_NAME_START) != 0) {
		as_lex_name(lex, token);
	} else {
		/* Looks up the character in the set of punctuators. */
		found = NULL;
		if (c != 0)
			found = strchr(AS_PUNCT_CHARS, c);

		/* Refuses a character that begins no token: reports it once and moves past it. */
		if (found == NULL) {
			zc_error(lex->diag, &lex->loc, "unexpected character '%c'", c);
			lex->position++;
			status = -1;
		} else {
			as_lex_punct(lex, token);
		}
	}

	/* Reports a token that could not be read. */
	if (status != 0)
		return -1;

	/* Succeeded: the token is filled in. */
	return 0;
}

/* Returns the value of a digit character of any base up to 16, or 16 for another character. */
static unsigned
as_digit_value(
	int c)
{
	/* Decimal digits are 0 to 9. */
	if (c >= '0' && c <= '9')
		return (unsigned)(c - '0');

	/* The letters a to f and A to F are 10 to 15. */
	if (c >= 'a' && c <= 'f')
		return (unsigned)(c - 'a') + 10;
	if (c >= 'A' && c <= 'F')
		return (unsigned)(c - 'A') + 10;

	/* Any other character is no digit of any base. */
	return 16;
}

/*
 * Measures a suffix of a C integer constant at text[start]: its length when the
 * letters from start to the end of the run of name characters are one of u, l,
 * ul, lu, ll, ull and llu (the letters of ll in the same case, u in either), or
 * 0 when they are not.
 */
static size_t
as_integer_suffix(
	const char *text,
	size_t start,
	size_t end)
{
	size_t run_end;
	size_t index;
	int seen_u;
	int seen_l;
	int c;

	/* Finds the end of the run of name characters. */
	run_end = start;
	while (run_end < end && (as_char_class((unsigned char)text[run_end]) & AS_CHAR_NAME) != 0)
		run_end++;

	/* Takes at most one u and at most one l or ll, in either order. */
	seen_u = 0;
	seen_l = 0;
	index = start;
	while (index < run_end) {
		c = (unsigned char)text[index];
		if ((c == 'u' || c == 'U') && !seen_u) {
			seen_u = 1;
			index++;
		} else if ((c == 'l' || c == 'L') && !seen_l) {
			seen_l = 1;
			index++;
			if (index < run_end && text[index] == c)
				index++;
		} else {
			return 0;
		}
	}

	/* Succeeded when the whole run was a suffix. */
	return run_end - start;
}

/* Reads a number or a numeric label reference: 0, or -1 after a diagnostic. */
static int
as_lex_number(
	struct as_lexer *lex,
	struct as_token *token)
{
	const char *text;
	size_t start;
	size_t end;
	size_t run_end;
	size_t digits;
	size_t index;
	size_t suffix_length;
	unsigned class_bits;
	unsigned after_class;
	unsigned base;
	unsigned digit;
	uint64_t value;
	int c;
	int suffix;
	int overflow;
	int bad_digit;
	int is_reference;

	text = lex->text;
	start = lex->position;
	end = lex->length;

	/* Measures the run of decimal digits the token starts with. */
	run_end = start;
	while (run_end < end) {
		c = (unsigned char)text[run_end];
		class_bits = as_char_class(c);
		if ((class_bits & AS_CHAR_DIGIT) == 0)
			break;
		run_end++;
	}

	/* Looks at the letter after the run and at the character after the letter. */
	suffix = 0;
	if (run_end < end)
		suffix = (unsigned char)text[run_end];
	after_class = 0;
	if (run_end + 1 < end)
		after_class = as_char_class((unsigned char)text[run_end + 1]);

	/*
	 * A decimal run, then 'b' or 'f', then no name character is a numeric
	 * label reference: "1b" is the nearest label 1 before, "2f" the
	 * nearest label 2 after.  A binary number such as "0b1" has a digit
	 * after the 'b', so it is not taken for one.
	 */
	is_reference = 0;
	if (suffix == 'b' || suffix == 'f')
		is_reference = 1;
	if ((after_class & AS_CHAR_NAME) != 0)
		is_reference = 0;
	if (is_reference) {
		value = 0;
		overflow = 0;

		/* Reads the label number from the digits before the letter. */
		for (index = start;
		     index < run_end;
		     index++) {
			digit = (unsigned)(text[index] - '0');
			if (value > (UINT64_MAX - digit) / 10)
				overflow = 1;
			value = value * 10 + digit;
		}

		/* Refuses a label number that does not fit in 64 bits. */
		lex->position = run_end + 1;
		if (overflow) {
			zc_error(lex->diag, &lex->loc, "numeric label is too large");
			return -1;
		}

		/* Succeeded: a reference to the nearest label of that number. */
		token->kind = AS_TOK_LOCAL_REF;
		token->text = text + start;
		token->length = run_end + 1 - start;
		token->number = value;
		token->forward = (suffix == 'f');
		return 0;
	}

	/* Chooses the base from the prefix: "0x" is hexadecimal, "0b" binary, a leading 0 and more digits octal. */
	base = 10;
	digits = start;
	if (text[start] == '0' && start + 1 < end) {
		c = (unsigned char)text[start + 1];
		if (c == 'x' || c == 'X') {
			base = 16;
			digits = start + 2;
		} else if (c == 'b' || c == 'B') {
			base = 2;
			digits = start + 2;
		} else if (run_end - start > 1) {
			base = 8;
		}
	}

	/* Reads the digits of the number, remembering a digit outside the base and an overflow of 64 bits. */
	value = 0;
	overflow = 0;
	bad_digit = 0;
	index = digits;
	while (index < end) {
		c = (unsigned char)text[index];
		class_bits = as_char_class(c);
		if ((class_bits & AS_CHAR_NAME) == 0)
			break;

		/*
		 * Skips a suffix of a C integer constant (u, l, ul, lu, ll, ull or
		 * llu, in either case) that ends the number, as the C preprocessor
		 * leaves it in a constant of a header; it does not change the value.
		 * None of its letters is a digit of any base, so it cannot be taken
		 * for the digits before it.
		 */
		digit = as_digit_value(c);
		if (digit >= base && index > digits) {
			suffix_length = as_integer_suffix(text, index, end);
			if (suffix_length != 0) {
				index += suffix_length;
				break;
			}
		}

		/* Refuses a letter or a digit that the base does not have. */
		if (digit >= base) {
			bad_digit = 1;
		} else {
			/* Detects a value that would no longer fit in 64 bits before it wraps. */
			if (value > (UINT64_MAX - digit) / base)
				overflow = 1;
			value = value * base + digit;
		}
		index++;
	}

	/* Moves past the whole run of name characters, so that a bad number is reported once. */
	lex->position = index;

	/* Refuses a prefix with no digits after it. */
	if (index == digits) {
		zc_error(lex->diag, &lex->loc, "number has no digits");
		return -1;
	}

	/* Refuses a character that is not a digit of the base. */
	if (bad_digit) {
		zc_error(lex->diag, &lex->loc, "invalid digit in number");
		return -1;
	}

	/* Refuses a number that does not fit in 64 bits. */
	if (overflow) {
		zc_error(lex->diag, &lex->loc, "number is too large");
		return -1;
	}

	/* Succeeded: the number. */
	token->kind = AS_TOK_NUMBER;
	token->text = text + start;
	token->length = index - start;
	token->number = value;
	return 0;
}

/* Reads a quoted string and decodes its escapes: 0, or -1 after a diagnostic. */
static int
as_lex_string(
	struct as_lexer *lex,
	struct as_token *token)
{
	const char *text;
	char *buffer;
	size_t start;
	size_t index;
	size_t end;
	size_t count;
	unsigned digit;
	unsigned long escape;
	int octal_digits;
	int c;
	int closed;

	text = lex->text;
	start = lex->position;
	end = lex->length;

	/* Allocates room for the decoded bytes: a decoded string is never longer than its text. */
	buffer = zc_xmalloc(end - start + 1);
	count = 0;
	closed = 0;

	/* Decodes characters up to the closing quote. */
	index = start + 1;
	while (index < end) {
		c = (unsigned char)text[index];
		index++;

		/* The closing quote ends the string. */
		if (c == '"') {
			closed = 1;
			break;
		}

		/* An ordinary character stands for itself. */
		if (c != '\\') {
			buffer[count] = (char)c;
			count++;
			continue;
		}

		/* A backslash at the end of the statement has nothing to escape. */
		if (index >= end)
			break;

		/* Decodes the escape sequence after the backslash. */
		c = (unsigned char)text[index];
		index++;
		switch (c) {
		case 'n':
			buffer[count] = '\n';
			break;

		case 't':
			buffer[count] = '\t';
			break;

		case 'r':
			buffer[count] = '\r';
			break;

		case 'b':
			buffer[count] = '\b';
			break;

		case 'f':
			buffer[count] = '\f';
			break;

		case 'v':
			buffer[count] = '\v';
			break;

		case 'a':
			buffer[count] = '\a';
			break;

		case '\\':
			buffer[count] = '\\';
			break;

		case '"':
			buffer[count] = '"';
			break;

		case 'x':
			/* Reads one or two hexadecimal digits. */
			escape = 0;
			digit = 16;
			if (index < end)
				digit = as_digit_value((unsigned char)text[index]);
			if (digit >= 16) {
				zc_error(lex->diag, &lex->loc, "\\x needs a hexadecimal digit");
				lex->position = end;
				free(buffer);
				return -1;
			}
			escape = digit;
			index++;
			if (index < end)
				digit = as_digit_value((unsigned char)text[index]);
			if (index < end && digit < 16) {
				escape = escape * 16 + digit;
				index++;
			}
			buffer[count] = (char)escape;
			break;

		default:
			/* Reads one to three octal digits, or refuses an unknown escape. */
			if (c < '0' || c > '7') {
				zc_error(lex->diag, &lex->loc, "unknown escape sequence in string");
				lex->position = end;
				free(buffer);
				return -1;
			}
			escape = (unsigned long)(c - '0');
			octal_digits = 1;
			while (index < end && octal_digits < 3) {
				c = (unsigned char)text[index];
				if (c < '0' || c > '7')
					break;
				escape = escape * 8 + (unsigned long)(c - '0');
				octal_digits++;
				index++;
			}
			if (escape > 255) {
				zc_error(lex->diag, &lex->loc, "octal escape is out of range");
				lex->position = end;
				free(buffer);
				return -1;
			}
			buffer[count] = (char)escape;
			break;
		}
		count++;
	}

	/* Refuses a string with no closing quote. */
	if (!closed) {
		zc_error(lex->diag, &lex->loc, "unterminated string");
		lex->position = end;
		free(buffer);
		return -1;
	}

	/* Succeeded: the token owns the decoded bytes until the next token is read. */
	buffer[count] = '\0';
	lex->string_buffer = buffer;
	lex->position = index;
	token->kind = AS_TOK_STRING;
	token->text = text + start;
	token->length = index - start;
	token->string = buffer;
	token->string_length = count;
	return 0;
}

/* Reads a name of letters, digits, '_', '.' and '$'. */
static void
as_lex_name(
	struct as_lexer *lex,
	struct as_token *token)
{
	size_t start;
	size_t index;
	unsigned class_bits;
	int c;

	start = lex->position;

	/* Reads characters while they can continue a name. */
	index = start;
	while (index < lex->length) {
		c = (unsigned char)lex->text[index];
		class_bits = as_char_class(c);
		if ((class_bits & AS_CHAR_NAME) == 0)
			break;
		index++;
	}

	/* Succeeded: the name, which ends the token. */
	token->kind = AS_TOK_NAME;
	token->text = lex->text + start;
	token->length = index - start;
	lex->position = index;
}

/* Reads one or two punctuator characters; the first is one of AS_PUNCT_CHARS. */
static void
as_lex_punct(
	struct as_lexer *lex,
	struct as_token *token)
{
	int c;
	int next_c;
	int punct;

	c = (unsigned char)lex->text[lex->position];

	/* Reads the character as a one-character punctuator. */
	token->kind = AS_TOK_PUNCT;
	token->text = lex->text + lex->position;
	token->length = 1;
	token->punct = c;
	lex->position++;

	/* Joins the two-character operators into one punctuator. */
	next_c = 0;
	if (lex->position < lex->length)
		next_c = (unsigned char)lex->text[lex->position];
	punct = as_lex_pair(c, next_c);
	if (punct != 0) {
		token->length = 2;
		token->punct = punct;
		lex->position++;
	}
}

/*
 * Returns the punctuator that the characters c and next_c make together,
 * or 0 when they are two punctuators.
 */
static int
as_lex_pair(
	int c,
	int next_c)
{
	/* The pairs of the expression grammar. */
	if (c == '<' && next_c == '<')
		return AS_PUNCT_SHL;
	if (c == '>' && next_c == '>')
		return AS_PUNCT_SHR;
	if (c == '=' && next_c == '=')
		return AS_PUNCT_EQ;
	if (c == '!' && next_c == '=')
		return AS_PUNCT_NE;
	if (c == '<' && next_c == '>')
		return AS_PUNCT_NE;
	if (c == '<' && next_c == '=')
		return AS_PUNCT_LE;
	if (c == '>' && next_c == '=')
		return AS_PUNCT_GE;
	if (c == '&' && next_c == '&')
		return AS_PUNCT_LAND;
	if (c == '|' && next_c == '|')
		return AS_PUNCT_LOR;

	/* Any other pair is two punctuators. */
	return 0;
}

/* Skips spaces and tabs. */
static void
as_lex_skip_space(
	struct as_lexer *lex)
{
	unsigned class_bits;
	int c;

	/* Moves past every space and tab. */
	while (lex->position < lex->length) {
		c = (unsigned char)lex->text[lex->position];
		class_bits = as_char_class(c);
		if ((class_bits & AS_CHAR_SPACE) == 0)
			break;
		lex->position++;
	}
}
