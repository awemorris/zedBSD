/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Translation phases 1 to 3 (C90 5.1.1.2): trigraphs and line splicing into
 * a clean text with a map back to physical positions, then preprocessing
 * tokens with their spacing and line-start flags.
 *
 * Phases 1 and 2 run once over a whole file, so the tokenizer reads plain
 * text; the line map keeps every token's physical line and column for
 * diagnostics.  In assembler mode an unterminated quote is an ordinary
 * character, because assembly comments may hold apostrophes.
 *
 * The clean text always ends in a new-line (a missing one is added with a
 * warning) and then in a NUL, so the scanners may look one character past
 * the last one they have tested.  A new-line ends a logical line: the
 * tokenizer returns 0 once per new-line and -1 at the end of the text.
 *
 * The scanners take a mode.  A skipped group is read loosely, where an
 * unterminated quote is no error (C90 6.8.1 only requires the tokens of a
 * skipped group to be well formed up to the directive names).  A standalone
 * string is read quietly, so that the caller can try a join of two
 * spellings without a message.  A text line that is written out as text
 * (cpp, -E) may hold an apostrophe of prose: its open quote is only a
 * warning there, as the literal never reaches a compiler.  So is one on a
 * directive line there; the open literal is then an other token, which a
 * directive that takes a literal refuses.
 *
 * Values referenced: trigraph table, C90 5.2.1.1; operators and punctuators,
 * C90 3.1.5 and 3.1.6 (the draft numbering of 6.1.5 and 6.1.6); pp-number
 * grammar, C90 3.1.8; header-name grammar, C90 3.1.7.
 * Procedure referenced: translation phases 1 to 3, C90 5.1.1.2 (draft 2.1.1.2);
 * longest-match tokenization, C90 3.1 (draft "the longest sequence of
 * characters that could constitute a preprocessing token").
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "cpp/pp.h"

/*
 * The modes the scanners run in; they travel in the argument named loose.
 */
#define LEX_LOOSE	0x01	/* a skipped group: an unterminated quote is not an error */
#define LEX_QUIET	0x02	/* no diagnostic at all; only the bad indicator reports an error */
#define LEX_COMMENTS	0x04	/* a text line read with keep_comments: a comment is a token of its own */
#define LEX_OPEN_QUOTE	0x08	/* a line of the text output: an unterminated quote is a warning */

/*
 * What skip_white reports through its saw_space argument.
 */
#define LEX_WHITE_SEEN		0x01	/* white space or a comment was skipped */
#define LEX_WHITE_UNTERMINATED	0x02	/* a comment ran to the end of the text */

/*
 * The punctuators of three characters.
 *
 * Longest match tries these first, then the two-character table, then the
 * single characters, so that "<<=" is one token and "<<" followed by "="
 * is not.
 */
static const char *const punctuators_3[] = {
	"...", "<<=", ">>="
};

/*
 * The punctuators of two characters (C90 3.1.5 and 3.1.6).
 */
static const char *const punctuators_2[] = {
	"->", "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&",
	"||", "*=", "/=", "%=", "+=", "-=", "&=", "^=", "|=", "##"
};

/*
 * The punctuators of one character (C90 3.1.5 and 3.1.6).
 */
static const char punctuators_1[] = "[](){}.&*+-~!/%<>^|?:;=,#";

/*
 * One digraph and the punctuator it is spelled instead of.
 *
 * Values referenced: C99 6.4.6 paragraph 3.
 */
struct digraph_entry {
	const char *text;		/* the digraph as written */
	const char *standard;		/* the punctuator it stands for */
};

/*
 * The six digraphs, the longest first so that %:%: is not read as %: and %:.
 *
 * A digraph token keeps its own spelling; only the spelling of the operator
 * it stands for is reported to scan_digraph's caller.
 */
static const struct digraph_entry digraph_table[] = {
	{ "%:%:", "##" },
	{ "<:", "[" },
	{ ":>", "]" },
	{ "<%", "{" },
	{ "%>", "}" },
	{ "%:", "#" }
};

static void map_add(struct pp_source *source, size_t offset, unsigned long line, unsigned long column);
static int trigraph_replacement(int third);
static size_t skip_white(struct pp_state *pp, struct pp_source *source, int *saw_space, int loose);
static size_t scan_identifier(const char *text, size_t position, int utf8);
static size_t scan_pp_number(const char *text, size_t position, int c99, int c23);
static size_t scan_quoted(struct pp_state *pp, struct pp_source *source, size_t position, int quote, int loose, int *terminated);
static size_t scan_punctuator(const char *text, size_t position, int c23);
static int is_identifier_start(int character);
static int is_identifier_char(int character);
static int starts_line_comment(struct pp_state *pp, const struct pp_source *source, size_t position, int mode);
static size_t skip_line_comment(const char *text, size_t position);
static size_t scan_comment(struct pp_state *pp, struct pp_source *source, size_t position, int mode, int *bad);
static const char *comment_spelling(struct pp_state *pp, const char *text, size_t length, size_t *spelled_length);
static size_t scan_digraph(const char *text, size_t position, const char **spelling);
static size_t scan_ucn(struct pp_state *pp, struct pp_source *source, size_t position, int in_identifier, int mode);
static size_t scan_encoding_prefix(const char *text, size_t position, enum pp_standard standard);
static size_t utf8_sequence_length(const char *text, size_t position);
static size_t ucn_length(const char *text, size_t position);
static int hex_digit_value(int character);
static const char *intern_identifier(struct pp_state *pp, const char *text, size_t length, size_t *interned_length);
static size_t newline_length(const char *text, size_t length, size_t position);
static size_t clean_text(struct pp_state *pp, struct pp_source *source, const char *text, size_t length, int *ends_in_splice);
static size_t find_comment_end(const char *text, size_t length, size_t from);
static size_t scan_header_name(const char *text, size_t length, size_t position);
static int matches_at(const char *text, size_t position, const char *pattern);
static size_t scan_token(struct pp_state *pp, struct pp_source *source, size_t start, int header_name_allowed, int mode, enum pp_token_kind *kind, int *bad);
static int lex_next(struct pp_state *pp, struct pp_source *source, int header_name_allowed, int mode, struct pp_token *token, int *bad);

/*
 * Phases 1-2 into a new source; 0 or -1.
 *
 * A UTF-8 byte order mark (EF BB BF) at the very start of the text is
 * skipped without a diagnostic: it is no source character of the program.
 * Folds trigraphs, joins the lines a backslash ends, turns CR LF into LF and
 * records where every clean line came from.  The source gets the path as its
 * name and presumed name and the include depth; its parent and system flag
 * are left for the caller.  A NUL byte is warned about once and kept as a
 * space; a non-empty text that does not end in a new-line gets one, which
 * lacks_newline records for the caller, and a warning when a
 * backslash-newline ends it.  A source is always produced, so the result is 0.  Trigraphs are
 * left as they are when the options say no_trigraphs.
 */
int
pp_source_load(
	struct pp_state *pp,
	const char *path,
	const char *text,
	size_t length,
	unsigned depth,
	struct pp_source **source)
{
	struct pp_source *loaded;
	struct zc_loc loc;
	size_t clean_length;
	int ends_in_splice;
	int needs_newline;

	/* Starts a source that knows its file, its include depth and an empty line map. */
	loaded = zc_xcalloc(1, sizeof(*loaded));
	if (path != NULL) {
		loaded->path = pp_intern(pp, path, strlen(path));
		loaded->presumed = loaded->path;
	}
	loaded->depth = depth;
	loaded->at_line_start = 1;
	zc_vec_init(&loaded->line_map, sizeof(struct pp_line_entry));
	zc_vec_init(&loaded->conditions, sizeof(struct pp_condition));
	zc_vec_init(&loaded->marker_includers, sizeof(const char *));

	/* A byte order mark at the start of the file is not part of the program. */
	if (length >= 3 && (unsigned char)text[0] == 0xEFU && (unsigned char)text[1] == 0xBBU && (unsigned char)text[2] == 0xBFU) {
		text += 3;
		length -= 3;
	}

	/* Runs phases 1 and 2 over the whole text. */
	clean_length = clean_text(pp, loaded, text, length, &ends_in_splice);

	/* Finds out whether a non-empty text lacks the new-line that must end it. */
	needs_newline = 0;
	if (length > 0) {
		if (clean_length == 0)
			needs_newline = 1;
		else if (loaded->text[clean_length - 1] != '\n')
			needs_newline = 1;
	}

	/* Adds the missing new-line: a backslash that joins the last line with nothing is warned about here, and a last line that just stops is left to the caller, who knows the kind of file. */
	if (needs_newline) {
		if (ends_in_splice) {
			loc = pp_source_loc(loaded, clean_length);
			zc_warning(pp->diag, &loc, "backslash-newline at end of file");
		} else {
			loaded->lacks_newline = 1;
		}

		loaded->text[clean_length] = '\n';
		clean_length++;
	}

	/* Terminates the clean text so that the scanners may read one character past a test. */
	loaded->text[clean_length] = '\0';
	loaded->length = clean_length;
	loaded->position = 0;

	/* Succeeded: hands the source to the caller. */
	*source = loaded;
	return 0;
}

/*
 * Frees a source, its clean text, line map and condition stack.
 */
void
pp_source_free(
	struct pp_source *source)
{
	/* Accepts NULL so that unwinding code need not test. */
	if (source == NULL)
		return;

	/* Releases what the source owns, then the source. */
	free(source->text);
	zc_vec_free(&source->line_map);
	zc_vec_free(&source->conditions);
	zc_vec_free(&source->marker_includers);
	free(source);
}

/*
 * Phase 3: next token of the line; 1 token, 0 at end of line (newline consumed), -1 at end of file.
 *
 * The token carries LEADING_SPACE when white space or a comment came before
 * it on its line and LINE_START when it is the first token of its logical
 * line.  header_name_allowed lets "<x>" and "\"x\"" read as one header-name
 * token (only an #include line has them).  A lexical error is diagnosed and
 * the text up to the next new-line or quote is returned as a token, so that
 * reading goes on.
 */
int
pp_lex_token(
	struct pp_state *pp,
	struct pp_source *source,
	int header_name_allowed,
	struct pp_token *token)
{
	int bad;
	int mode;
	int status;

	/* The text output writes a directive line with an open quote as it stands, or refuses the literal where it is an operand. */
	mode = 0;
	if (pp->text_output != 0)
		mode |= LEX_OPEN_QUOTE;

	/* Reads the token; a lexical error was already diagnosed. */
	bad = 0;
	status = lex_next(pp, source, header_name_allowed, mode, token, &bad);

	/* Reports the token, the end of the line or the end of the text. */
	return status;
}

/*
 * As pp_lex_token for a token of a text line: with keep_comments a comment
 * is a PP_TOKEN_COMMENT token of its own.
 */
int
pp_lex_text_token(
	struct pp_state *pp,
	struct pp_source *source,
	struct pp_token *token)
{
	int bad;
	int mode;

	/* Keeps the comments only when the text output asked for them. */
	mode = 0;
	if (pp->options->keep_comments != 0)
		mode |= LEX_COMMENTS;

	/* The text output writes a line with an open quote as it stands. */
	if (pp->text_output != 0)
		mode |= LEX_OPEN_QUOTE;

	/* Reads the token; a lexical error was already diagnosed. */
	bad = 0;
	return lex_next(pp, source, 0, mode, token, &bad);
}

/*
 * Consumes the rest of the line, lexing loosely (skipped groups).
 */
void
pp_lex_skip_line(
	struct pp_state *pp,
	struct pp_source *source)
{
	struct pp_token token;
	int bad;
	int status;

	/* Reads tokens, ignoring them, until the new-line or the end of the text. */
	do {
		bad = 0;
		status = lex_next(pp, source, 0, LEX_LOOSE, &token, &bad);
	} while (status > 0);
}

/*
 * Presumed file/line/column of a clean offset.
 *
 * The line map holds an entry where each physical line starts, after each
 * joined line and after each trigraph, so the column inside an entry is the
 * entry's column plus the distance in clean characters.
 */
struct zc_loc
pp_source_loc(
	const struct pp_source *source,
	size_t offset)
{
	struct zc_loc loc;
	const struct pp_line_entry *entry;
	size_t low;
	size_t high;
	size_t middle;
	long presumed_line;

	loc.file = source->presumed;
	loc.line = 0;
	loc.column = 0;

	/* A source without a map (a bare string) has no position to tell. */
	if (source->line_map.count == 0)
		return loc;

	/* Finds the first entry that starts after the offset by bisection. */
	low = 0;
	high = source->line_map.count;
	while (low < high) {
		middle = low + (high - low) / 2;
		entry = zc_vec_at(&source->line_map, middle);
		if (entry->offset <= offset)
			low = middle + 1;
		else
			high = middle;
	}

	/* Takes the entry before it; an offset before the first entry belongs to the first. */
	if (low > 0)
		low--;
	entry = zc_vec_at(&source->line_map, low);

	/* Applies the #line adjustment to the physical line, never going below 0. */
	presumed_line = (long)entry->line + source->line_offset;
	if (presumed_line < 0)
		presumed_line = 0;
	loc.line = (unsigned long)presumed_line;
	loc.column = entry->column;
	if (offset > entry->offset)
		loc.column += (unsigned long)(offset - entry->offset);

	/* Succeeded: the position of the character at the offset. */
	return loc;
}

/*
 * Lexes a standalone string (## result, -D value); quiet: no diagnostics, a lexical error only returns -1; 0 or -1.
 *
 * At most max_tokens tokens are read; *count tells how many.  A string that
 * holds more tokens than that is cut there without a verdict on the rest.
 * The tokens' locations name no file and count columns from 1.
 */
int
pp_lex_spelling(
	struct pp_state *pp,
	const char *text,
	size_t length,
	int quiet,
	struct pp_token *tokens,
	unsigned max_tokens,
	unsigned *count)
{
	struct pp_source scratch;
	struct pp_token token;
	unsigned stored;
	int mode;
	int bad;
	int failed;
	int status;

	/* Makes a one-line source from a copy of the string, closed by a new-line. */
	memset(&scratch, 0, sizeof(scratch));
	scratch.text = zc_xmalloc(length + 2);
	if (length > 0)
		memcpy(scratch.text, text, length);
	scratch.text[length] = '\n';
	scratch.text[length + 1] = '\0';
	scratch.length = length + 1;
	scratch.at_line_start = 1;
	zc_vec_init(&scratch.line_map, sizeof(struct pp_line_entry));
	map_add(&scratch, 0, 1, 1);

	/* Chooses whether errors are diagnosed. */
	mode = 0;
	if (quiet)
		mode = LEX_QUIET;

	/* Reads tokens until the end, the limit or the first lexical error. */
	stored = 0;
	failed = 0;
	while (stored < max_tokens) {
		bad = 0;
		status = lex_next(pp, &scratch, 0, mode, &token, &bad);
		if (bad)
			failed = 1;
		if (failed)
			break;
		if (status < 0)
			break;
		if (status == 0)
			continue;
		tokens[stored] = token;
		stored++;
	}

	/* Releases the scratch source; the tokens' spellings live in the intern table. */
	free(scratch.text);
	zc_vec_free(&scratch.line_map);

	/* Reports how many tokens were read. */
	*count = stored;

	/* Reports the lexical error, if any. */
	if (failed)
		return -1;

	/* Succeeded: every token up to the end or the limit was read. */
	return 0;
}

/*
 * Tells whether a token is a character constant or string literal left open
 * to the end of its line (the text output reads one as an other token),
 * which cannot be read back even on its own.  Nothing is diagnosed.
 */
int
pp_lex_open_literal(
	struct pp_state *pp,
	const struct pp_token *token)
{
	struct pp_token tokens[2];
	unsigned count;
	int status;

	/* Only a quoted token can be left open. */
	if (token->kind != PP_TOKEN_CHAR_CONSTANT && token->kind != PP_TOKEN_STRING_LITERAL && token->kind != PP_TOKEN_OTHER)
		return 0;
	if (memchr(token->spelling, '\'', token->length) == NULL && memchr(token->spelling, '"', token->length) == NULL)
		return 0;

	/* Reads the spelling alone, quietly: an open quote is a lexical error. */
	count = 0;
	status = pp_lex_spelling(pp, token->spelling, token->length, 1, tokens, 2, &count);
	if (status < 0)
		return 1;

	/* The quote is closed. */
	return 0;
}

/*
 * Interns length bytes of text in the preprocessor's table.
 */
const char *
pp_intern(
	struct pp_state *pp,
	const char *text,
	size_t length)
{
	const char *interned;

	/* Looks the spelling up, adding it when it is new. */
	interned = zc_intern_text(&pp->intern, text, length);

	/* Succeeded: the unique copy of the spelling. */
	return interned;
}

/* Records the physical line and column of the clean text at offset. */
static void
map_add(
	struct pp_source *source,
	size_t offset,
	unsigned long line,
	unsigned long column)
{
	struct pp_line_entry *last;
	struct pp_line_entry *entry;

	/* A second position for the same offset replaces the first, so offsets stay increasing. */
	if (source->line_map.count > 0) {
		last = zc_vec_at(&source->line_map, source->line_map.count - 1);
		if (last->offset == offset) {
			last->line = line;
			last->column = column;
			return;
		}
	}

	/* Appends the new position. */
	entry = zc_vec_push(&source->line_map);
	entry->offset = offset;
	entry->line = line;
	entry->column = column;
}

/* The character ??x stands for, or 0. */
static int
trigraph_replacement(
	int third)
{
	/* Maps the third character of each of the nine trigraphs of C90 5.2.1.1 to what it stands for. */
	switch (third) {
	case '=':
		return '#';
	case '(':
		return '[';
	case '/':
		return '\\';
	case ')':
		return ']';
	case '\'':
		return '^';
	case '<':
		return '{';
	case '!':
		return '|';
	case '>':
		return '}';
	case '-':
		return '~';
	default:
		break;
	}

	/* Reports that ?? followed by this character is not a trigraph. */
	return 0;
}

/*
 * Skips white space and comments from the source's position and returns the
 * position of what follows; saw_space gets the LEX_WHITE_* bits.
 */
static size_t
skip_white(
	struct pp_state *pp,
	struct pp_source *source,
	int *saw_space,
	int loose)
{
	const char *text;
	size_t length;
	size_t position;
	size_t after;
	struct zc_loc loc;
	int character;
	int next;
	int is_comment;

	text = source->text;
	length = source->length;
	position = source->position;

	/* Skips white space and comments until something else turns up. */
	for (;;) {
		if (position >= length)
			break;
		character = (unsigned char)text[position];

		/* White space is a separator only. */
		if (character == ' ' || character == '\t' || character == '\v' || character == '\f') {
			*saw_space |= LEX_WHITE_SEEN;
			position++;
			continue;
		}
		if (character != '/')
			break;

		/* A comment kept as a token ends the white space in front of it. */
		if ((loose & LEX_COMMENTS) != 0)
			break;

		/* A comment is replaced by one space; one that never closes swallows the rest of the text. */
		next = (unsigned char)text[position + 1];
		if (next == '*') {
			*saw_space |= LEX_WHITE_SEEN;
			after = find_comment_end(text, length, position + 2);
			if (after != 0) {
				position = after;
				continue;
			}

			*saw_space |= LEX_WHITE_UNTERMINATED;
			if ((loose & LEX_QUIET) == 0) {
				loc = pp_source_loc(source, position);
				zc_error(pp->diag, &loc, "unterminated comment");
			}
			position = length;
			break;
		}

		/* A line comment ends before its new-line. */
		is_comment = starts_line_comment(pp, source, position, loose);
		if (is_comment) {
			*saw_space |= LEX_WHITE_SEEN;
			after = skip_line_comment(text, position);
			if (after <= position)
				after = position + 2;
			position = after;
			continue;
		}
		break;
	}

	/* Succeeded: the position of the first character that is not white space. */
	return position;
}

/*
 * Returns the end of the identifier starting at position.
 *
 * With utf8 set, a well-formed UTF-8 sequence of a character from U+0080 on
 * continues the identifier as well (see utf8_sequence_length).
 */
static size_t
scan_identifier(
	const char *text,
	size_t position,
	int utf8)
{
	size_t end;
	size_t sequence;
	int continues;

	/* Takes letters, digits and underscores; the first one was tested by the caller. */
	end = position;
	for (;;) {
		continues = is_identifier_char((unsigned char)text[end]);
		if (continues) {
			end++;
			continue;
		}

		/* A well-formed UTF-8 character outside ASCII is an identifier character where it is accepted. */
		sequence = 0;
		if (utf8)
			sequence = utf8_sequence_length(text, end);
		if (sequence == 0)
			break;

		end += sequence;
	}

	/* Succeeded: the end of the longest identifier. */
	return end;
}

/*
 * Returns the length of the well-formed UTF-8 sequence of a character from
 * U+0080 on that starts at position, or 0 when none does.
 *
 * A sequence is two to four bytes: a lead byte and one to three
 * continuation bytes (10xxxxxx).  The shortest form must be used (no lead
 * byte C0 or C1, E0 followed by less than A0, F0 followed by less than
 * 90), no surrogate (ED followed by more than 9F) and no value above
 * U+10FFFF (a lead byte above F4, F4 followed by more than 8F) is allowed.
 * The text ends in a NUL, which is no continuation byte, so a sequence cut
 * short by the end of the text is not one.
 *
 * Values referenced: the well-formed UTF-8 byte sequences of RFC 3629 (its
 * syntax of UTF-8 octet sequences) and [C23] 5.2.1.2 and 6.4.2.1 (multibyte
 * characters in identifiers).
 */
static size_t
utf8_sequence_length(
	const char *text,
	size_t position)
{
	unsigned lead;
	unsigned second;
	size_t length;
	size_t index;
	unsigned low;
	unsigned high;

	/* ASCII, a stray continuation byte and the shortest-form violations C0 and C1 are no lead byte. */
	lead = (unsigned char)text[position];
	if (lead < 0xC2 || lead > 0xF4)
		return 0;

	/* The lead byte tells how many bytes the sequence has. */
	length = 2;
	if (lead >= 0xF0)
		length = 4;
	else if (lead >= 0xE0)
		length = 3;

	/* The second byte has a narrower range after E0, ED, F0 and F4, which excludes overlong forms, surrogates and values above U+10FFFF. */
	low = 0x80;
	high = 0xBF;
	if (lead == 0xE0)
		low = 0xA0;
	else if (lead == 0xED)
		high = 0x9F;
	else if (lead == 0xF0)
		low = 0x90;
	else if (lead == 0xF4)
		high = 0x8F;

	second = (unsigned char)text[position + 1];
	if (second < low || second > high)
		return 0;

	/* Every byte after the second is any continuation byte. */
	for (index = 2; index < length; index++) {
		if (((unsigned char)text[position + index] & 0xC0) != 0x80)
			return 0;
	}

	/* Succeeded: the sequence is well formed. */
	return length;
}

/*
 * Returns the end of the pp-number starting at position (C90 6.1.8).
 *
 * With c99 set, a sign also follows p and P (C99 6.4.8, for hexadecimal
 * floating constants) and a universal character name continues the number.
 * With c23 set, a single quote followed by a digit or a nondigit is a digit
 * separator that continues the number, and a well-formed UTF-8 character
 * from U+0080 on continues it like an identifier character.
 *
 * Values referenced: pp-number grammar, C90 3.1.8 and C99 6.4.8;
 * [C23] 6.4.8 (pp-number ' digit, pp-number ' nondigit and
 * pp-number identifier-continue).
 */
static size_t
scan_pp_number(
	const char *text,
	size_t position,
	int c99,
	int c23)
{
	size_t end;
	size_t ucn;
	size_t sequence;
	int character;
	int next;
	int continues;

	/* A number may start with a period, which the caller saw is followed by a digit. */
	end = position;
	if (text[end] == '.')
		end++;

	/* Extends over digits, identifier characters, periods and the signs after an exponent letter. */
	for (;;) {
		character = (unsigned char)text[end];
		if (character == 'e' || character == 'E' ||
		    (c99 && (character == 'p' || character == 'P'))) {
			next = (unsigned char)text[end + 1];
			if (next == '+' || next == '-') {
				end += 2;
				continue;
			}
		}

		/* A well-formed universal character name is part of the number in the later standards. */
		if (c99 && character == '\\') {
			ucn = ucn_length(text, end);
			if (ucn > 0) {
				end += ucn;
				continue;
			}
		}

		/* A digit separator is part of the number only when a digit or a nondigit follows it. */
		if (c23 && character == '\'') {
			next = (unsigned char)text[end + 1];
			continues = is_identifier_char(next);
			if (!continues && next == '\\') {
				ucn = ucn_length(text, end + 1);
				if (ucn > 0)
					continues = 1;
			}

			if (!continues) {
				sequence = utf8_sequence_length(text, end + 1);
				if (sequence > 0)
					continues = 1;
			}

			/* Takes the quote alone: the character after it is read by the next round. */
			if (continues) {
				end++;
				continue;
			}

			break;
		}

		/* A UTF-8 character outside ASCII continues the number as it continues an identifier. */
		if (c23 && character >= 0x80) {
			sequence = utf8_sequence_length(text, end);
			if (sequence > 0) {
				end += sequence;
				continue;
			}
		}

		continues = is_identifier_char(character);
		if (!continues && character != '.')
			break;
		end++;
	}

	/* Succeeded: the end of the longest pp-number. */
	return end;
}

/*
 * Returns the end of a character constant or string literal, telling whether
 * its quote was closed.  position is at the opening quote; an unclosed
 * literal ends before the new-line, which is no part of it.
 */
static size_t
scan_quoted(
	struct pp_state *pp,
	struct pp_source *source,
	size_t position,
	int quote,
	int loose,
	int *terminated)
{
	const char *text;
	size_t length;
	size_t end;
	struct zc_loc loc;
	int character;

	text = source->text;
	length = source->length;
	*terminated = 0;

	/* Walks to the closing quote, passing over the character after each backslash. */
	end = position + 1;
	while (end < length) {
		character = (unsigned char)text[end];

		/* The matching quote ends the literal. */
		if (character == quote) {
			*terminated = 1;
			end++;
			break;
		}

		/* A new-line ends an unclosed literal. */
		if (character == '\n')
			break;

		/* A backslash protects the next character, unless that is the new-line. */
		if (character == '\\' && end + 1 < length && text[end + 1] != '\n') {
			end += 2;
			continue;
		}
		end++;
	}

	/* Diagnoses an unclosed literal, except where it is allowed to be one. */
	if (!*terminated && !pp->options->assembler && !pp->options->traditional && (loose & (LEX_LOOSE | LEX_QUIET)) == 0) {
		loc = pp_source_loc(source, position);
		if ((loose & LEX_OPEN_QUOTE) != 0)
			zc_warning(pp->diag, &loc, "missing terminating %c character", quote);
		else if (quote == '\'')
			zc_error(pp->diag, &loc, "unterminated character constant");
		else
			zc_error(pp->diag, &loc, "unterminated string literal");
	}

	/* Succeeded: the end of the literal. */
	return end;
}

/*
 * Length of the longest punctuator at position, 0 if none.
 *
 * With c23 set, two colons are one punctuator.
 *
 * Values referenced: [C23] 6.4.6 paragraph 1 (the punctuator ::).
 */
static size_t
scan_punctuator(
	const char *text,
	size_t position,
	int c23)
{
	size_t index;
	int matched;
	int character;
	const char *found;

	/* Tries the three-character punctuators first, so that the longest match wins. */
	for (index = 0;
	     index < ZC_COUNTOF(punctuators_3);
	     index++) {
		matched = matches_at(text, position, punctuators_3[index]);
		if (matched)
			return 3;
	}

	/* Then the two-character ones. */
	for (index = 0;
	     index < ZC_COUNTOF(punctuators_2);
	     index++) {
		matched = matches_at(text, position, punctuators_2[index]);
		if (matched)
			return 2;
	}

	/* C23 adds the scope punctuator :: to them. */
	if (c23) {
		matched = matches_at(text, position, "::");
		if (matched)
			return 2;
	}

	/* Then a single character; the terminating NUL is not one. */
	character = (unsigned char)text[position];
	if (character == 0)
		return 0;
	found = strchr(punctuators_1, character);
	if (found != NULL)
		return 1;

	/* Reports that no punctuator starts here. */
	return 0;
}

/* Tells whether a character may start an identifier. */
static int
is_identifier_start(
	int character)
{
	/* Letters of the basic character set and the underscore start one. */
	if (character >= 'a' && character <= 'z')
		return 1;
	if (character >= 'A' && character <= 'Z')
		return 1;
	if (character == '_')
		return 1;

	/* Reports that anything else, including '$' and bytes above 127, does not. */
	return 0;
}

/* Tells whether a character may continue an identifier. */
static int
is_identifier_char(
	int character)
{
	int starts;

	/* Anything that starts an identifier continues it. */
	starts = is_identifier_start(character);
	if (starts)
		return 1;

	/* So does a decimal digit. */
	if (character >= '0' && character <= '9')
		return 1;

	/* Reports that nothing else does. */
	return 0;
}

/*
 * Tells whether a // comment starts at position: 1 or 0.
 *
 * In ISO C90 as named (-std=c89, -ansi) two slashes are two operators, as in
 * a division with a block comment right after it.  C90 has the first use in
 * a unit diagnosed: the comment that the GNU dialect takes under -pedantic,
 * and in ISO C90 two operators that a // comment was likely meant by.
 *
 * Procedure referenced: C99 6.4.9 paragraph 2; C90 6.1.9.
 */
static int
starts_line_comment(
	struct pp_state *pp,
	const struct pp_source *source,
	size_t position,
	int mode)
{
	struct zc_loc loc;
	int is_silent;

	/* The traditional mode reads the slashes as text. */
	if (source->text[position] != '/' || source->text[position + 1] != '/' || pp->options->traditional)
		return 0;

	/* The later standards have the comment, and assembler input whatever the standard. */
	if (pp->options->standard != PP_STD_C89 || pp->options->assembler)
		return 1;

	/* A second use, a system header and a skipped group are left without a diagnostic. */
	is_silent = (mode & (LEX_LOOSE | LEX_QUIET));
	if (pp->line_comment_reported != 0 || source->system != 0)
		is_silent = 1;

	/* ISO C90 has two operators, never an error in themselves: a valid program may hold them. */
	loc = pp_source_loc(source, position);
	if (pp->options->strict_iso != 0) {
		if (is_silent == 0 && source->text[position + 2] != '*') {
			pp->line_comment_reported = 1;
			zc_warning(pp->diag, &loc, "'//' does not start a comment in ISO C90; it is read as two '/' operators");
		}

		return 0;
	}

	/* The GNU dialect takes the comment, an extension that -pedantic asks to be told of. */
	if (is_silent == 0 && pp->options->pedantic != 0) {
		pp->line_comment_reported = 1;
		if (pp->options->pedantic_errors != 0)
			zc_error(pp->diag, &loc, "a '//' comment is an extension of ISO C90");
		else
			zc_warning(pp->diag, &loc, "a '//' comment is an extension of ISO C90");
	}

	/* Succeeded: the slashes start a comment. */
	return 1;
}

/*
 * Skips a // comment and returns the position of the new-line that ends it.
 *
 * text[position] and text[position + 1] are the two slashes.  The new-line is
 * not part of the comment.  Backslash-newline pairs were joined by phase 2,
 * so a comment continues over them already.
 *
 * Procedure referenced: C99 6.4.9 paragraph 2.
 */
static size_t
skip_line_comment(
	const char *text,
	size_t position)
{
	size_t end;

	/* Walks past the two slashes to the new-line, or to the terminating NUL of the text. */
	end = position + 2;
	while (text[end] != '\n' && text[end] != '\0')
		end++;

	/* Succeeded: the position of the new-line that ends the comment. */
	return end;
}

/*
 * Reads one of the six digraphs and returns its length, or 0 when none starts at position.
 *
 * *spelling gets the punctuator the digraph stands for.
 */
static size_t
scan_digraph(
	const char *text,
	size_t position,
	const char **spelling)
{
	size_t index;
	int matched;

	/* Tries the digraphs in table order, which puts the longest first. */
	for (index = 0;
	     index < ZC_COUNTOF(digraph_table);
	     index++) {
		matched = matches_at(text, position, digraph_table[index].text);
		if (matched) {
			*spelling = digraph_table[index].standard;
			return strlen(digraph_table[index].text);
		}
	}

	/* Reports that no digraph starts here. */
	return 0;
}

/* Returns the value of a hexadecimal digit, or -1 for any other character. */
static int
hex_digit_value(
	int character)
{
	/* Maps the three ranges of hexadecimal digits to their values. */
	if (character >= '0' && character <= '9')
		return character - '0';
	if (character >= 'a' && character <= 'f')
		return character - 'a' + 10;
	if (character >= 'A' && character <= 'F')
		return character - 'A' + 10;

	/* Reports that the character is no hexadecimal digit. */
	return -1;
}

/*
 * Returns the length of the well-formed universal character name at position, or 0.
 *
 * A name is a backslash, u and four hexadecimal digits, or a backslash, U
 * and eight.  Its value is not looked at.
 *
 * Values referenced: universal-character-name grammar, C99 6.4.3.
 */
static size_t
ucn_length(
	const char *text,
	size_t position)
{
	size_t digits;
	size_t index;
	int value;

	/* A universal character name starts with a backslash and u or U. */
	if (text[position] != '\\')
		return 0;
	digits = 0;
	if (text[position + 1] == 'u')
		digits = 4;
	else if (text[position + 1] == 'U')
		digits = 8;
	if (digits == 0)
		return 0;

	/* Every digit position must hold a hexadecimal digit; the NUL ends the text, so the loop stops there. */
	for (index = 0;
	     index < digits;
	     index++) {
		value = hex_digit_value((unsigned char)text[position + 2 + index]);
		if (value < 0)
			return 0;
	}

	/* Succeeded: the backslash, the letter and the digits. */
	return 2 + digits;
}

/*
 * Interns the spelling of an identifier, with each universal character name
 * in it written in one form, and sets *interned_length to the length of that
 * spelling.
 *
 * An identifier is the same identifier whichever name designates its
 * characters, so \u00e9, \u00E9 and \U000000e9 must find the same macro.
 * The form is \u and four upper-case digits for a value up to FFFF, \U and
 * eight upper-case digits above.  A spelling without a backslash is interned
 * as it is.
 *
 * Values referenced: C99 6.4.3 paragraph 2 (\UXXXXXXXX and \uXXXX designate
 * the character whose short identifier is the digits), C99 6.4.2.1.
 */
static const char *
intern_identifier(
	struct pp_state *pp,
	const char *text,
	size_t length,
	size_t *interned_length)
{
	static const char digits[] = "0123456789ABCDEF";
	struct zc_buf converted;
	const char *interned;
	unsigned long value;
	size_t name;
	size_t index;
	size_t count;
	int shift;

	*interned_length = length;

	/* An identifier without a universal character name keeps its spelling. */
	if (memchr(text, '\\', length) == NULL)
		return pp_intern(pp, text, length);

	/* Rewrites each name in the one form; the scanner put only whole names in the identifier. */
	zc_buf_init(&converted);
	index = 0;
	while (index < length) {
		name = 0;
		if (text[index] == '\\') {
			if (index + 1 < length && text[index + 1] == 'u')
				name = 6;
			else if (index + 1 < length && text[index + 1] == 'U')
				name = 10;
		}

		if (name == 0 || index + name > length) {
			zc_buf_putc(&converted, (unsigned char)text[index]);
			index++;
			continue;
		}

		/* Reads the value of the name. */
		value = 0;
		for (count = 2; count < name; count++)
			value = value * 16 + (unsigned long)hex_digit_value((unsigned char)text[index + count]);

		/* Writes the short form for a value that fits four digits, the long form otherwise. */
		zc_buf_putc(&converted, '\\');
		if (value <= 0xFFFFUL) {
			zc_buf_putc(&converted, 'u');
			shift = 12;
		} else {
			zc_buf_putc(&converted, 'U');
			shift = 28;
		}
		while (shift >= 0) {
			zc_buf_putc(&converted, (unsigned char)digits[(value >> shift) & 0xFUL]);
			shift -= 4;
		}

		index += name;
	}

	/* Interns the rewritten spelling. */
	interned = pp_intern(pp, (const char *)converted.data, converted.length);
	*interned_length = converted.length;
	zc_buf_free(&converted);

	/* Succeeded: the spelling in the one form. */
	return interned;
}

/*
 * Reads a \u or \U universal character name and checks its value.
 *
 * Returns the position after the name.  Text that is not a well-formed name
 * gives position back, so that the caller ends its token there.  A name with
 * a value that C99 6.4.3 does not allow is diagnosed (unless mode asks for
 * silence) and still read as a whole, so that the token is not split.  The
 * ranges of Annex D are not checked.  The callers are the identifier rules:
 * a name in a character constant or string literal is checked where the
 * literal is converted.
 *
 * Values referenced: C99 6.4.3 paragraph 2: no value below 00A0 other than
 * 0024, 0040 and 0060, none from D800 to DFFF, none above 10FFFF.  [C23]
 * 6.4.3 paragraph 2: outside a character constant or string literal no
 * control character and no member of the basic character set, which holds
 * $, @ and ` (5.2.1), so nothing below 00A0.
 */
static size_t
scan_ucn(
	struct pp_state *pp,
	struct pp_source *source,
	size_t position,
	int in_identifier,
	int mode)
{
	const char *text;
	struct zc_loc loc;
	char spelling[16];
	unsigned long value;
	size_t length;
	size_t index;
	int forbidden;

	ZC_UNUSED_PARAMETER(in_identifier);

	text = source->text;

	/* Finds how long the name is; a malformed one is not a name. */
	length = ucn_length(text, position);
	if (length == 0)
		return position;

	/* Reads the digits into the value of the character. */
	value = 0;
	for (index = 2;
	     index < length;
	     index++)
		value = value * 16 + (unsigned long)hex_digit_value((unsigned char)text[position + index]);

	/* Applies the three prohibitions of the constraint. */
	forbidden = 0;
	if (value < 0xA0UL &&
	    (pp->options->standard >= PP_STD_C23 ||
	     (value != 0x24UL &&
	      value != 0x40UL &&
	      value != 0x60UL)))
		forbidden = 1;
	else if (value >= 0xD800UL && value <= 0xDFFFUL)
		forbidden = 1;
	else if (value > 0x10FFFFUL)
		forbidden = 1;

	/* Diagnoses a forbidden value, naming the name as it was written. */
	if (forbidden && (mode & (LEX_LOOSE | LEX_QUIET)) == 0) {
		memcpy(spelling, text + position, length);
		spelling[length] = '\0';
		loc = pp_source_loc(source, position);
		zc_error(pp->diag, &loc, "universal character name %s is not allowed", spelling);
	}

	/* Succeeded: the position after the name. */
	return position + length;
}

/*
 * Reads a u8, u or U prefix of a string literal or character constant and returns its length, or 0.
 *
 * Only a prefix that is followed by the opening quote counts.  u8 has no
 * character constants before C23.
 *
 * Values referenced: [C17] 6.4.4.4 and 6.4.5 (encoding prefixes);
 * [C23] 6.4.4.5 (the encoding prefix u8 of a character constant).
 */
static size_t
scan_encoding_prefix(
	const char *text,
	size_t position,
	enum pp_standard standard)
{
	/* u8 prefixes string literals, and from C23 on character constants too. */
	if (text[position] == 'u' && text[position + 1] == '8') {
		if (text[position + 2] == '"')
			return 2;
		if (standard >= PP_STD_C23 && text[position + 2] == '\'')
			return 2;
	}

	/* u and U prefix both string literals and character constants. */
	if (text[position] == 'u' || text[position] == 'U') {
		if (text[position + 1] == '"' || text[position + 1] == '\'')
			return 1;
	}

	/* Reports that no encoding prefix starts here. */
	return 0;
}

/* Returns 1 for a new-line at position, 2 for a CR LF there, else 0. */
static size_t
newline_length(
	const char *text,
	size_t length,
	size_t position)
{
	/* Nothing lies at or after the end. */
	if (position >= length)
		return 0;

	/* A line feed is a new-line by itself. */
	if (text[position] == '\n')
		return 1;

	/* A carriage return is one only in front of a line feed; alone it is an ordinary character. */
	if (text[position] == '\r' && position + 1 < length && text[position + 1] == '\n')
		return 2;

	/* Reports that this is no new-line. */
	return 0;
}

/*
 * Runs phases 1 and 2 over length bytes of text into source->text and the
 * line map, and returns the number of clean characters (the buffer has room
 * for the new-line and the NUL that the caller adds).  *ends_in_splice tells
 * whether the last thing read was a backslash-newline.
 */
static size_t
clean_text(
	struct pp_state *pp,
	struct pp_source *source,
	const char *text,
	size_t length,
	int *ends_in_splice)
{
	char *clean;
	size_t in;
	size_t out;
	size_t skip;
	size_t consumed;
	unsigned long line;
	unsigned long column;
	struct zc_loc loc;
	int character;
	int replacement;
	int is_trigraph;
	int nul_reported;

	/* Gets room for the clean text: never longer than the input plus a new-line and a NUL. */
	clean = zc_xmalloc(length + 2);
	source->text = clean;
	in = 0;
	out = 0;
	line = 1;
	column = 1;
	nul_reported = 0;
	*ends_in_splice = 0;
	map_add(source, 0, 1, 1);

	/* Reads the input one source character at a time. */
	while (in < length) {
		character = (unsigned char)text[in];
		consumed = 1;
		is_trigraph = 0;

		/* Folds a trigraph into the character it stands for, unless the run has no trigraphs. */
		if (pp->options->no_trigraphs == 0 && character == '?' && in + 2 < length && text[in + 1] == '?') {
			replacement = trigraph_replacement((unsigned char)text[in + 2]);
			if (replacement != 0) {
				character = replacement;
				consumed = 3;
				is_trigraph = 1;
			}
		}

		/* Joins a backslash that ends its line (possibly written ??/) with the next line. */
		if (character == '\\') {
			skip = newline_length(text, length, in + consumed);
			if (skip != 0) {
				in += consumed + skip;
				line++;
				column = 1;
				*ends_in_splice = 1;
				map_add(source, out, line, column);
				continue;
			}
		}
		*ends_in_splice = 0;

		/* Ends the line at a new-line; CR LF is turned into the one character LF. */
		if (!is_trigraph) {
			skip = newline_length(text, length, in);
			if (skip != 0) {
				clean[out] = '\n';
				out++;
				in += skip;
				line++;
				column = 1;
				map_add(source, out, line, column);
				continue;
			}
		}

		/* Replaces a NUL byte by a space and warns about the first one. */
		if (character == 0) {
			if (!nul_reported) {
				loc = pp_source_loc(source, out);
				zc_warning(pp->diag, &loc, "null character treated as a space");
				nul_reported = 1;
			}
			character = ' ';
		}

		/* Copies the character; a trigraph shifts the physical columns, so it gets its own map entry. */
		clean[out] = (char)character;
		out++;
		in += consumed;
		column += consumed;
		if (is_trigraph)
			map_add(source, out, line, column);
	}

	/* Succeeded: the clean text has out characters. */
	return out;
}

/*
 * Returns the end of the comment at position, or 0 when none starts there.
 *
 * A comment that never closes runs to the end of the text, after a
 * diagnostic; a // comment (see starts_line_comment) ends before its
 * new-line.
 */
static size_t
scan_comment(
	struct pp_state *pp,
	struct pp_source *source,
	size_t position,
	int mode,
	int *bad)
{
	const char *text;
	size_t after;
	struct zc_loc loc;
	int is_comment;

	text = source->text;
	if (text[position] != '/')
		return 0;

	/* A block comment ends after its closing pair, or at the end of the text. */
	if (text[position + 1] == '*') {
		after = find_comment_end(text, source->length, position + 2);
		if (after != 0)
			return after;
		*bad = 1;
		if ((mode & LEX_QUIET) == 0) {
			loc = pp_source_loc(source, position);
			zc_error(pp->diag, &loc, "unterminated comment");
		}
		return source->length;
	}

	/* A line comment runs to its new-line. */
	is_comment = starts_line_comment(pp, source, position, mode);
	if (is_comment)
		return skip_line_comment(text, position);

	/* Not a comment. */
	return 0;
}

/*
 * Returns the interned spelling of a kept comment of length bytes at text.
 *
 * A // comment read inside the arguments of a macro is spelled as a block
 * comment, since the arguments may be written on one line with text after
 * them; its own text is kept, so a star-slash in it ends that comment early.
 */
static const char *
comment_spelling(
	struct pp_state *pp,
	const char *text,
	size_t length,
	size_t *spelled_length)
{
	struct zc_buf block;
	const char *spelling;

	/* A comment outside the arguments, or a block comment, is kept as written. */
	*spelled_length = length;
	if ((pp->collecting_arguments == 0 && pp->reading_definition == 0) || text[1] != '/')
		return pp_intern(pp, text, length);

	/* Writes the line comment's text between the pairs of a block comment. */
	zc_buf_init(&block);
	zc_buf_puts(&block, "/*");
	zc_buf_append(&block, text + 2, length - 2);
	zc_buf_puts(&block, " */");
	spelling = pp_intern(pp, (const char *)block.data, block.length);
	*spelled_length = block.length;
	zc_buf_free(&block);
	return spelling;
}

/* Returns the position after the asterisk-slash that closes a comment whose body starts at from, or 0 if it never closes. */
static size_t
find_comment_end(
	const char *text,
	size_t length,
	size_t from)
{
	size_t index;

	/* Looks for an asterisk followed by a slash, starting after the opening pair so that a slash-asterisk-slash does not close itself. */
	for (index = from;
	     index + 1 < length;
	     index++) {
		if (text[index] == '*' && text[index + 1] == '/')
			return index + 2;
	}

	/* Reports that the comment is not closed. */
	return 0;
}

/*
 * Returns the end of a header-name (C90 3.1.7) at position, or 0 if none: a
 * non-empty run up to ">" for "<" or up to a second quote for a quote,
 * without a new-line in it.  Backslashes mean nothing in it.
 */
static size_t
scan_header_name(
	const char *text,
	size_t length,
	size_t position)
{
	size_t end;
	int close;

	/* Chooses the closing character from the opening one. */
	close = '"';
	if (text[position] == '<')
		close = '>';

	/* Looks for the closing character before the end of the line. */
	end = position + 1;
	while (end < length && text[end] != '\n' && text[end] != close)
		end++;
	if (end >= length || text[end] != close)
		return 0;

	/* An empty sequence is no header-name. */
	if (end == position + 1)
		return 0;

	/* Succeeded: the position after the closing character. */
	return end + 1;
}

/* Tells whether the text at position starts with pattern; the NUL ends the text, so no pattern runs past it. */
static int
matches_at(
	const char *text,
	size_t position,
	const char *pattern)
{
	size_t index;

	/* Compares the characters of the pattern with those of the text. */
	for (index = 0;
	     pattern[index] != '\0';
	     index++) {
		if (text[position + index] != pattern[index])
			return 0;
	}

	/* Succeeded: the whole pattern matched. */
	return 1;
}

/*
 * Scans the token that starts at start and returns its end, with its kind.
 * *bad is set when the token is a lexical error that was (or in quiet mode
 * would have been) diagnosed.
 */
static size_t
scan_token(
	struct pp_state *pp,
	struct pp_source *source,
	size_t start,
	int header_name_allowed,
	int mode,
	enum pp_token_kind *kind,
	int *bad)
{
	const char *text;
	size_t length;
	size_t end;
	size_t prefix;
	size_t after;
	size_t sequence;
	size_t operator_length;
	const char *digraph_spelling;
	int character;
	int quote;
	int terminated;
	int is_start;
	int c99;
	int c23;

	text = source->text;
	length = source->length;
	character = (unsigned char)text[start];

	/* Reads a header-name where the directive allows one; otherwise the characters are read as ordinary tokens. */
	if (header_name_allowed && (character == '<' || character == '"')) {
		end = scan_header_name(text, length, start);
		if (end != 0) {
			*kind = PP_TOKEN_HEADER_NAME;
			return end;
		}
	}

	/* Finds the prefix of a character constant or string literal: L always, u8 u U from C11 on. */
	prefix = 0;
	if (character == 'L' && (text[start + 1] == '\'' || text[start + 1] == '"'))
		prefix = 1;
	else if (pp->options->standard >= PP_STD_C11)
		prefix = scan_encoding_prefix(text, start, pp->options->standard);

	/* Reads a character constant or a string literal. */
	quote = (unsigned char)text[start + prefix];
	if (quote == '\'' || quote == '"') {
		end = scan_quoted(pp, source, start + prefix, quote, mode, &terminated);
		if (quote == '\'')
			*kind = PP_TOKEN_CHAR_CONSTANT;
		else
			*kind = PP_TOKEN_STRING_LITERAL;
		if (terminated)
			return end;

		/* An unclosed quote in assembler input is a lone character, as in a comment's apostrophe. */
		if (pp->options->assembler || pp->options->traditional) {
			if (prefix == 0) {
				*kind = PP_TOKEN_OTHER;
				return start + 1;
			}
		} else {
			if ((mode & LEX_LOOSE) == 0)
				*bad = 1;

			/* In the text output the open literal is an other token, which no directive takes for a literal. */
			if ((mode & LEX_OPEN_QUOTE) != 0)
				*kind = PP_TOKEN_OTHER;
			return end;
		}
	}

	/* C23 reads a well-formed UTF-8 character outside ASCII as an identifier character (an extension of the permitted set). */
	c23 = 0;
	if (pp->options->standard >= PP_STD_C23)
		c23 = 1;

	/* In the later standards a universal character name may begin an identifier too (C99 6.4.2.1). */
	is_start = is_identifier_start(character);
	if (!is_start && c23) {
		sequence = utf8_sequence_length(text, start);
		if (sequence > 0)
			is_start = 1;
	}

	after = start;
	if (!is_start &&
	    character == '\\' &&
	    pp->options->standard != PP_STD_C89)
		after = scan_ucn(pp, source, start, 1, mode);

	/* Reads an identifier; the later standards may continue it with universal character names. */
	if (is_start || after > start) {
		end = scan_identifier(text, after, c23);
		if (pp->options->standard != PP_STD_C89) {
			while (text[end] == '\\' && (text[end + 1] == 'u' || text[end + 1] == 'U')) {
				after = scan_ucn(pp, source, end, 1, mode);
				if (after <= end)
					break;
				end = scan_identifier(text, after, c23);
			}
		}
		*kind = PP_TOKEN_IDENTIFIER;
		return end;
	}

	/* Reads a pp-number: a digit, or a period followed by a digit. */
	if ((character >= '0' && character <= '9') ||
	    (character == '.' && text[start + 1] >= '0' && text[start + 1] <= '9')) {
		*kind = PP_TOKEN_PP_NUMBER;
		c99 = 0;
		if (pp->options->standard != PP_STD_C89)
			c99 = 1;
		end = scan_pp_number(text, start, c99, c23);
		return end;
	}

	/* Reads a digraph in the later standards, where it is a punctuator spelled differently. */
	if (pp->options->standard != PP_STD_C89) {
		digraph_spelling = NULL;
		operator_length = scan_digraph(text, start, &digraph_spelling);
		if (operator_length > 0) {
			*kind = PP_TOKEN_PUNCTUATOR;
			return start + operator_length;
		}
	}

	/* Reads the longest punctuator. */
	operator_length = scan_punctuator(text, start, c23);
	if (operator_length > 0) {
		*kind = PP_TOKEN_PUNCTUATOR;
		return start + operator_length;
	}

	/* Anything else is one character of its own. */
	*kind = PP_TOKEN_OTHER;
	return start + 1;
}

/*
 * The reader behind the public functions: skips white space, then scans one
 * token or consumes the new-line.  *bad is set when a lexical error occurred.
 */
static int
lex_next(
	struct pp_state *pp,
	struct pp_source *source,
	int header_name_allowed,
	int mode,
	struct pp_token *token,
	int *bad)
{
	size_t start;
	size_t end;
	int white;
	int character;
	enum pp_token_kind kind;
	unsigned flags;

	memset(token, 0, sizeof(*token));

	/* Skips the white space and comments in front of the token. */
	white = 0;
	start = skip_white(pp, source, &white, mode);
	source->position = start;
	if ((white & LEX_WHITE_UNTERMINATED) != 0)
		*bad = 1;

	/* Reports the end of the text. */
	if (start >= source->length)
		return -1;

	/* Reports the end of the line; the next token starts a new logical line. */
	character = (unsigned char)source->text[start];
	if (character == '\n') {
		source->position = start + 1;
		source->at_line_start = 1;
		source->line_led_by_comment = 0;
		return 0;
	}

	/* Scans the token, a kept comment first, and makes sure that progress is made whatever the scanners said. */
	kind = PP_TOKEN_OTHER;
	end = 0;
	if ((mode & LEX_COMMENTS) != 0)
		end = scan_comment(pp, source, start, mode, bad);
	if (end > start)
		kind = PP_TOKEN_COMMENT;
	else
		end = scan_token(pp, source, start, header_name_allowed, mode, &kind, bad);
	if (end <= start) {
		end = start + 1;
		kind = PP_TOKEN_OTHER;
	}

	/* Works out the token's flags: spacing, first on its logical line, spelled in a system header. */
	flags = 0;
	if ((white & LEX_WHITE_SEEN) != 0)
		flags |= PP_TOKEN_LEADING_SPACE;
	if (source->at_line_start && source->line_led_by_comment == 0)
		flags |= PP_TOKEN_LINE_START;

	/* After kept comments that began the line, only a '#' starts it again, so the directive is still one and other text stays on the comments' line. */
	if (source->at_line_start && source->line_led_by_comment != 0 && kind == PP_TOKEN_PUNCTUATOR) {
		if ((end - start == 1 && source->text[start] == '#') ||
		    (end - start == 2 && source->text[start] == '%' && source->text[start + 1] == ':'))
			flags |= PP_TOKEN_LINE_START;
	}
	if (source->system)
		flags |= PP_TOKEN_SYSTEM_HEADER;

	/* Fills the token with its kind, spelling, place and origin. */
	token->kind = kind;
	token->length = end - start;
	if (kind == PP_TOKEN_IDENTIFIER)
		token->spelling = intern_identifier(pp, source->text + start, end - start, &token->length);
	else if (kind == PP_TOKEN_COMMENT)
		token->spelling = comment_spelling(pp, source->text + start, end - start, &token->length);
	else
		token->spelling = pp_intern(pp, source->text + start, end - start);
	token->loc = pp_source_loc(source, start);
	token->flags = flags;
	token->hide_set = 0;
	token->depth = source->depth;

	/* Moves past the token; a kept comment leaves the line at its start, as white space would. */
	source->position = end;
	if (kind == PP_TOKEN_COMMENT && source->at_line_start)
		source->line_led_by_comment = 1;
	else
		source->at_line_start = 0;

	/* Succeeded: one token was read. */
	return 1;
}
