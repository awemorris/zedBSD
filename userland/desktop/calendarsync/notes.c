/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The words of an event's HTML body (notes.h).
 *
 * One pass over the bytes: tags are dropped, blocks and <br> end lines, the
 * content of <script>, <style>, <title> and comments is left out, character
 * references are decoded and runs of white space become one space.  Lines are
 * trimmed, empty lines at either end are dropped and at most two stand
 * together.  A line that holds only &nbsp; is an empty line, as a mail program
 * writes one.  Bytes that are not well formed UTF-8 and control characters are
 * dropped.  The input needs no end byte.
 */

#include "userland/desktop/calendarsync/notes.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The longest tag name that is told apart, with its end byte. */
#define NOTES_NAME_ROOM		16

/* The most line ends kept in a row: the end of a line and two empty lines. */
#define NOTES_ENDS_MAX		3

/* The room the words start with. */
#define NOTES_FIRST_ROOM	256U

/* The first value past every character; numbers are held below it. */
#define NOTES_CODE_LIMIT	0x110000UL

/*
 * The words as they are gathered.  Line ends and a space are kept waiting and
 * written only before the next visible character, so none stands at the start
 * or the end of the text or of a line.
 */
struct notes_out {
	char *text;
	size_t length;
	size_t room;
	int ends;
	int space;
	int line_has;
	int line_seen;
};

/* What the tags of the body showed. */
struct notes_marks {
	int rich;
	int image;
};

/* One tag as it was read. */
struct notes_tag {
	char name[NOTES_NAME_ROOM];
	int closing;
	int styled;
	int self_closed;
	int complete;
	size_t end;
};

static int notes_is_space(unsigned char byte);
static int notes_is_alpha(unsigned char byte);
static unsigned char notes_lower(unsigned char byte);
static int notes_word_same(const char *text, size_t length, const char *word);
static int notes_name_in(const char *name, const char *const *names, size_t count);
static int notes_put(struct notes_out *out, const char *bytes, size_t count);
static int notes_grow(struct notes_out *out, size_t count);
static void notes_end_line(struct notes_out *out);
static void notes_end_block(struct notes_out *out);
static void notes_hard_space(struct notes_out *out);
static int notes_code(struct notes_out *out, unsigned long code);
static size_t notes_utf8_step(const unsigned char *data, size_t length, unsigned long *code);
static size_t notes_reference(const char *data, size_t length, struct notes_out *out, int *error);
static size_t notes_number(const char *data, size_t length, unsigned long *code);
static size_t notes_markup(const char *data, size_t length, struct notes_out *out, struct notes_marks *marks);
static size_t notes_skip_to(const char *data, size_t length, size_t from, const char *mark);
static void notes_tag_read(const char *data, size_t length, struct notes_tag *tag);
static size_t notes_attribute_read(const char *data, size_t length, size_t at, int *styled);
static void notes_tag_apply(const struct notes_tag *tag, struct notes_out *out, struct notes_marks *marks);
static size_t notes_hidden_end(const char *data, size_t length, size_t from, const char *name);

/*
 * Gives the words of an HTML body.
 *
 * *text is the caller's and "" for no words.  *rich is 1 when the body holds
 * decoration that writing plain text back would lose; a body without words is
 * decorated only by a picture.
 */
int
cs_notes_from_html(
	const char *html,
	size_t length,
	char **text,
	int *rich)
{
	struct notes_out out;
	struct notes_marks marks;
	const unsigned char *data;
	unsigned long code;
	size_t index;
	size_t used;
	size_t step;
	int blank;
	int error;

	/* Refuses missing arguments. */
	if (text == NULL || rich == NULL)
		return EINVAL;
	*text = NULL;
	*rich = 0;
	if (html == NULL)
		length = 0U;

	/* Starts with nothing gathered. */
	memset(&out, 0, sizeof(out));
	memset(&marks, 0, sizeof(marks));
	data = (const unsigned char *)html;

	/* A byte order mark at the start is no word. */
	index = 0U;
	if (length >= 3U && data[0] == 0xefU && data[1] == 0xbbU && data[2] == 0xbfU)
		index = 3U;

	/* Takes markup, references, white space and characters one at a time. */
	error = 0;
	while (index < length && error == 0) {
		if (data[index] == '<') {
			used = notes_markup(html + index, length - index, &out, &marks);
			if (used != 0U) {
				index += used;
				continue;
			}
		}

		/* A reference stands for one character; an ampersand alone is text. */
		if (data[index] == '&') {
			used = notes_reference(html + index, length - index, &out, &error);
			if (used != 0U) {
				index += used;
				continue;
			}
		}

		/* A line of the source is a space. */
		blank = notes_is_space(data[index]);
		if (blank != 0) {
			out.space = 1;
			index++;
			continue;
		}

		/* One character; a broken sequence loses its first byte. */
		step = notes_utf8_step(data + index, length - index, &code);
		if (step == 0U) {
			index++;
			continue;
		}
		error = notes_code(&out, code);
		index += step;
	}

	/* Ends the text; a body without words is the empty text. */
	if (error == 0)
		error = notes_grow(&out, 1U);
	if (error != 0) {
		free(out.text);
		return error;
	}
	out.text[out.length] = '\0';

	/* A body without words is decorated only by a picture. */
	*rich = marks.rich;
	if (out.length == 0U)
		*rich = marks.image;
	*text = out.text;

	/* Succeeded: the words are the caller's. */
	return 0;
}

/* Tells whether a byte is the white space of HTML. */
static int
notes_is_space(
	unsigned char byte)
{
	/* Space, tab and the line and page ends. */
	if (byte == ' ' || byte == '\t' || byte == '\n' || byte == '\f' || byte == '\r')
		return 1;

	/* Anything else. */
	return 0;
}

/* Tells whether a byte is an ASCII letter. */
static int
notes_is_alpha(
	unsigned char byte)
{
	/* Either case. */
	if (byte >= 'a' && byte <= 'z')
		return 1;
	if (byte >= 'A' && byte <= 'Z')
		return 1;

	/* Not a letter. */
	return 0;
}

/* Gives an ASCII capital as its small letter. */
static unsigned char
notes_lower(
	unsigned char byte)
{
	/* Capitals only change. */
	if (byte >= 'A' && byte <= 'Z')
		return (unsigned char)(byte - 'A' + 'a');

	/* Everything else stays. */
	return byte;
}

/* Tells whether a piece of text is a small-letter word, without minding its case. */
static int
notes_word_same(
	const char *text,
	size_t length,
	const char *word)
{
	size_t index;
	unsigned char one;

	/* Compares the bytes one at a time. */
	for (index = 0U; index < length; index++) {
		one = notes_lower((unsigned char)text[index]);
		if (word[index] == '\0' || (unsigned char)word[index] != one)
			return 0;
	}
	if (word[length] != '\0')
		return 0;

	/* Succeeded: the text is the word. */
	return 1;
}

/* Tells whether a tag name is one of names. */
static int
notes_name_in(
	const char *name,
	const char *const *names,
	size_t count)
{
	size_t index;
	int same;

	/* Looks at each name. */
	for (index = 0U; index < count; index++) {
		same = strcmp(name, names[index]);
		if (same == 0)
			return 1;
	}

	/* Not among them. */
	return 0;
}

/* Writes a visible character, after the line ends and the space that wait. */
static int
notes_put(
	struct notes_out *out,
	const char *bytes,
	size_t count)
{
	int ends;
	int error;

	/* Line ends before the first word are dropped. */
	ends = out->ends;
	if (out->length == 0U)
		ends = 0;

	/* Makes room for the ends, a space and the character. */
	error = notes_grow(out, (size_t)ends + 1U + count);
	if (error != 0)
		return error;

	/* Writes the waiting line ends. */
	while (ends > 0) {
		out->text[out->length] = '\n';
		out->length++;
		ends--;
	}
	out->ends = 0;

	/* A space stands only between words of one line. */
	if (out->space != 0 && out->line_seen != 0) {
		out->text[out->length] = ' ';
		out->length++;
	}
	out->space = 0;

	/* The character, which makes this line a line of words. */
	memcpy(out->text + out->length, bytes, count);
	out->length += count;
	out->line_has = 1;
	out->line_seen = 1;

	/* Succeeded: the character is written. */
	return 0;
}

/* Grows the room so count more bytes fit. */
static int
notes_grow(
	struct notes_out *out,
	size_t count)
{
	char *grown;
	size_t room;

	/* Room enough already. */
	if (out->room - out->length >= count)
		return 0;

	/* Doubles until the bytes fit. */
	room = out->room;
	if (room == 0U)
		room = NOTES_FIRST_ROOM;
	while (room - out->length < count)
		room *= 2U;

	/* The old words stay until the new room is had. */
	grown = realloc(out->text, room);
	if (grown == NULL)
		return ENOMEM;
	out->text = grown;
	out->room = room;

	/* Succeeded: the bytes fit. */
	return 0;
}

/* Ends the line, as <br> does. */
static void
notes_end_line(
	struct notes_out *out)
{
	/* One more line end waits, but no more than two empty lines. */
	if (out->ends < NOTES_ENDS_MAX)
		out->ends++;
	out->space = 0;
	out->line_has = 0;
	out->line_seen = 0;
}

/* Ends the line at the start or end of a block, unless the line is empty. */
static void
notes_end_block(
	struct notes_out *out)
{
	/* A block that follows a line end adds none. */
	if (out->line_has != 0)
		notes_end_line(out);
}

/* Takes a no-break space: a space that also makes its line one to keep. */
static void
notes_hard_space(
	struct notes_out *out)
{
	out->space = 1;
	out->line_has = 1;
}

/* Takes one character by its number: white space, control characters and no-break spaces are told apart. */
static int
notes_code(
	struct notes_out *out,
	unsigned long code)
{
	char bytes[4];
	size_t count;
	int error;

	/* The line ends and tab of the source are a space. */
	if (code == 0x09UL || code == 0x0aUL || code == 0x0cUL || code == 0x0dUL || code == 0x20UL) {
		out->space = 1;
		return 0;
	}

	/* Other control characters are dropped. */
	if (code < 0x20UL || (code >= 0x7fUL && code < 0xa0UL))
		return 0;

	/* A no-break space. */
	if (code == 0xa0UL) {
		notes_hard_space(out);
		return 0;
	}

	/* Writes the character in UTF-8. */
	if (code < 0x80UL) {
		bytes[0] = (char)code;
		count = 1U;
	} else if (code < 0x800UL) {
		bytes[0] = (char)(0xc0UL | (code >> 6));
		bytes[1] = (char)(0x80UL | (code & 0x3fUL));
		count = 2U;
	} else if (code < 0x10000UL) {
		bytes[0] = (char)(0xe0UL | (code >> 12));
		bytes[1] = (char)(0x80UL | ((code >> 6) & 0x3fUL));
		bytes[2] = (char)(0x80UL | (code & 0x3fUL));
		count = 3U;
	} else {
		bytes[0] = (char)(0xf0UL | (code >> 18));
		bytes[1] = (char)(0x80UL | ((code >> 12) & 0x3fUL));
		bytes[2] = (char)(0x80UL | ((code >> 6) & 0x3fUL));
		bytes[3] = (char)(0x80UL | (code & 0x3fUL));
		count = 4U;
	}
	error = notes_put(out, bytes, count);
	if (error != 0)
		return error;

	/* Succeeded: the character is taken. */
	return 0;
}

/* Reads one well formed UTF-8 character; 0 for a broken or cut sequence. */
static size_t
notes_utf8_step(
	const unsigned char *data,
	size_t length,
	unsigned long *code)
{
	unsigned long value;
	unsigned long lowest;
	size_t count;
	size_t index;

	/* The first byte says the length and the lowest value of that length. */
	if (data[0] < 0x80U) {
		*code = data[0];
		return 1U;
	}
	if (data[0] >= 0xc2U && data[0] <= 0xdfU) {
		count = 2U;
		value = data[0] & 0x1fU;
		lowest = 0x80UL;
	} else if (data[0] >= 0xe0U && data[0] <= 0xefU) {
		count = 3U;
		value = data[0] & 0x0fU;
		lowest = 0x800UL;
	} else if (data[0] >= 0xf0U && data[0] <= 0xf4U) {
		count = 4U;
		value = data[0] & 0x07U;
		lowest = 0x10000UL;
	} else {
		return 0U;
	}

	/* The sequence must be whole. */
	if (count > length)
		return 0U;
	for (index = 1U; index < count; index++) {
		if ((data[index] & 0xc0U) != 0x80U)
			return 0U;
		value = value << 6 | (unsigned long)(data[index] & 0x3fU);
	}

	/* Overlong forms, surrogates and values past the last character are broken. */
	if (value < lowest || value >= NOTES_CODE_LIMIT)
		return 0U;
	if (value >= 0xd800UL && value <= 0xdfffUL)
		return 0U;

	/* Succeeded: one character. */
	*code = value;
	return count;
}

/*
 * Decodes a character reference at the start of data.  Gives the bytes it
 * took, or 0 when the ampersand is text.
 */
static size_t
notes_reference(
	const char *data,
	size_t length,
	struct notes_out *out,
	int *error)
{
	static const char *const names[] = { "amp;", "lt;", "gt;", "quot;", "apos;", "nbsp;" };
	static const unsigned long codes[] = { '&', '<', '>', '"', '\'', 0xa0UL };
	unsigned long code;
	size_t index;
	size_t name_length;
	size_t used;
	int differs;

	/* A number: &#NN; or &#xHH;. */
	if (length >= 2U && data[1] == '#') {
		used = notes_number(data, length, &code);
		if (used == 0U)
			return 0U;

		/* A number that is no character is dropped. */
		if (code == 0UL || code >= NOTES_CODE_LIMIT)
			return used;
		if (code >= 0xd800UL && code <= 0xdfffUL)
			return used;
		*error = notes_code(out, code);
		return used;
	}

	/* A name that is known; one not known stays as written. */
	for (index = 0U; index < sizeof(names) / sizeof(names[0]); index++) {
		name_length = strlen(names[index]);
		if (name_length >= length)
			continue;
		differs = memcmp(data + 1, names[index], name_length);
		if (differs == 0) {
			*error = notes_code(out, codes[index]);
			return name_length + 1U;
		}
	}

	/* The ampersand is text. */
	return 0U;
}

/* Reads "&#...;" into its number, held at the limit; 0 when it is not whole. */
static size_t
notes_number(
	const char *data,
	size_t length,
	unsigned long *code)
{
	unsigned long value;
	unsigned long base;
	unsigned long digit;
	size_t at;
	size_t first;

	/* An x turns the digits hexadecimal. */
	at = 2U;
	base = 10UL;
	if (at < length && (data[at] == 'x' || data[at] == 'X')) {
		base = 16UL;
		at++;
	}

	/* Takes the digits, holding a large number at the limit. */
	value = 0UL;
	first = at;
	while (at < length) {
		if (data[at] >= '0' && data[at] <= '9') {
			digit = (unsigned long)(data[at] - '0');
		} else if (base == 16UL && data[at] >= 'a' && data[at] <= 'f') {
			digit = (unsigned long)(data[at] - 'a') + 10UL;
		} else if (base == 16UL && data[at] >= 'A' && data[at] <= 'F') {
			digit = (unsigned long)(data[at] - 'A') + 10UL;
		} else {
			break;
		}
		if (value < NOTES_CODE_LIMIT)
			value = value * base + digit;
		at++;
	}

	/* Without a digit and a semicolon it is not a reference. */
	if (at == first || at >= length || data[at] != ';')
		return 0U;

	/* Succeeded: the number is read. */
	*code = value;
	return at + 1U;
}

/*
 * Takes the markup at the start of data: a comment, a declaration or a tag.
 * Gives the bytes it took, or 0 when the '<' is text.
 */
static size_t
notes_markup(
	const char *data,
	size_t length,
	struct notes_out *out,
	struct notes_marks *marks)
{
	static const char *const hidden[] = { "script", "style", "title" };
	struct notes_tag tag;
	size_t end;
	int alpha;
	int differs;
	int is_hidden;

	/* A '<' alone at the end is text. */
	if (length < 2U)
		return 0U;

	/* A comment runs to "-->", a declaration or an instruction to '>'. */
	if (data[1] == '!') {
		differs = 1;
		if (length >= 4U)
			differs = memcmp(data, "<!--", 4U);
		if (differs == 0) {
			end = notes_skip_to(data, length, 2U, "-->");
			return end;
		}
		end = notes_skip_to(data, length, 2U, ">");
		return end;
	}
	if (data[1] == '?') {
		end = notes_skip_to(data, length, 2U, ">");
		return end;
	}

	/* A name starts a tag; "</" before anything else is skipped as a comment is. */
	if (data[1] == '/') {
		alpha = 0;
		if (length >= 3U)
			alpha = notes_is_alpha((unsigned char)data[2]);
		if (alpha == 0) {
			end = notes_skip_to(data, length, 2U, ">");
			return end;
		}
	} else {
		alpha = notes_is_alpha((unsigned char)data[1]);
		if (alpha == 0)
			return 0U;
	}

	/* A tag cut off at the end says nothing. */
	notes_tag_read(data, length, &tag);
	if (tag.complete == 0)
		return tag.end;
	notes_tag_apply(&tag, out, marks);

	/* The content of a script, a style or a title is not text. */
	is_hidden = notes_name_in(tag.name, hidden, sizeof(hidden) / sizeof(hidden[0]));
	if (is_hidden != 0 && tag.closing == 0 && tag.self_closed == 0) {
		end = notes_hidden_end(data, length, tag.end, tag.name);
		return end;
	}

	/* The tag alone was taken. */
	return tag.end;
}

/* Gives the bytes up to the end of the next mark from a place, or all of them. */
static size_t
notes_skip_to(
	const char *data,
	size_t length,
	size_t from,
	const char *mark)
{
	size_t at;
	size_t width;
	int differs;

	/* Looks for the mark at each place. */
	width = strlen(mark);
	for (at = from; at + width <= length; at++) {
		differs = memcmp(data + at, mark, width);
		if (differs == 0)
			return at + width;
	}

	/* Not closed: the rest belongs to it. */
	return length;
}

/* Reads a tag: its name, whether it has a style, and where it ends. */
static void
notes_tag_read(
	const char *data,
	size_t length,
	struct notes_tag *tag)
{
	size_t at;
	size_t used;
	int blank;
	int styled;

	/* The '<', and the '/' of a closing tag. */
	memset(tag, 0, sizeof(*tag));
	at = 1U;
	if (data[at] == '/') {
		tag->closing = 1;
		at++;
	}

	/* The name in small letters; a name too long to hold is none of those known. */
	used = 0U;
	while (at < length) {
		blank = notes_is_space((unsigned char)data[at]);
		if (blank != 0 || data[at] == '/' || data[at] == '>')
			break;
		if (used + 1U < sizeof(tag->name))
			tag->name[used] = (char)notes_lower((unsigned char)data[at]);
		used++;
		at++;
	}
	if (used >= sizeof(tag->name))
		used = 0U;
	tag->name[used] = '\0';

	/* The attributes, up to the '>'. */
	styled = 0;
	while (at < length) {
		blank = notes_is_space((unsigned char)data[at]);
		if (blank != 0) {
			at++;
			continue;
		}
		if (data[at] == '>') {
			tag->complete = 1;
			at++;
			break;
		}
		if (data[at] == '/') {
			at++;
			if (at < length && data[at] == '>')
				tag->self_closed = 1;
			continue;
		}
		at = notes_attribute_read(data, length, at, &styled);
	}

	/* Where the reading ended. */
	tag->styled = styled;
	tag->end = at;
}

/* Reads one attribute, marking a style with a value; the value may be quoted either way or not. */
static size_t
notes_attribute_read(
	const char *data,
	size_t length,
	size_t at,
	int *styled)
{
	size_t name_start;
	size_t name_length;
	size_t value_length;
	char quote;
	int blank;
	int same;

	/* The name; its first byte is taken whatever it is, so the reading moves on. */
	name_start = at;
	at++;
	while (at < length) {
		blank = notes_is_space((unsigned char)data[at]);
		if (blank != 0 || data[at] == '=' || data[at] == '/' || data[at] == '>')
			break;
		at++;
	}
	name_length = at - name_start;

	/* White space may stand on both sides of the '='. */
	while (at < length) {
		blank = notes_is_space((unsigned char)data[at]);
		if (blank == 0)
			break;
		at++;
	}
	if (at >= length || data[at] != '=')
		return at;
	at++;
	while (at < length) {
		blank = notes_is_space((unsigned char)data[at]);
		if (blank == 0)
			break;
		at++;
	}
	if (at >= length)
		return at;

	/* A quoted value runs to its quote, a bare one to white space or '>'. */
	value_length = 0U;
	if (data[at] == '"' || data[at] == '\'') {
		quote = data[at];
		at++;
		while (at < length && data[at] != quote) {
			at++;
			value_length++;
		}
		if (at < length)
			at++;
	} else {
		while (at < length) {
			blank = notes_is_space((unsigned char)data[at]);
			if (blank != 0 || data[at] == '>')
				break;
			at++;
			value_length++;
		}
	}

	/* A style that says something decorates its element. */
	same = notes_word_same(data + name_start, name_length, "style");
	if (same != 0 && value_length != 0U)
		*styled = 1;

	/* Gives the place after the attribute. */
	return at;
}

/* Marks decoration and pictures and ends lines for one tag. */
static void
notes_tag_apply(
	const struct notes_tag *tag,
	struct notes_out *out,
	struct notes_marks *marks)
{
	static const char *const plain[] = { "html", "head", "meta", "title", "style", "body", "div", "p", "br", "span" };
	static const char *const styleable[] = { "html", "head", "body", "div", "p", "span", "br" };
	static const char *const blocks[] = { "p", "div", "li", "tr", "h1", "h2", "h3", "h4", "h5", "h6" };
	int is_plain;
	int is_styleable;
	int is_block;
	int same;

	/* An element outside the plain ones, or a plain one with a style, is decoration. */
	is_plain = notes_name_in(tag->name, plain, sizeof(plain) / sizeof(plain[0]));
	is_styleable = notes_name_in(tag->name, styleable, sizeof(styleable) / sizeof(styleable[0]));
	if (is_plain == 0)
		marks->rich = 1;
	if (is_styleable != 0 && tag->styled != 0)
		marks->rich = 1;

	/* A picture decorates even a body without words. */
	same = strcmp(tag->name, "img");
	if (same == 0)
		marks->image = 1;

	/* A <br> ends the line, a block ends a line that is not empty. */
	same = strcmp(tag->name, "br");
	if (same == 0) {
		notes_end_line(out);
		return;
	}
	is_block = notes_name_in(tag->name, blocks, sizeof(blocks) / sizeof(blocks[0]));
	if (is_block != 0)
		notes_end_block(out);
}

/* Gives the bytes up to the end of the closing tag of a hidden element, or all of them. */
static size_t
notes_hidden_end(
	const char *data,
	size_t length,
	size_t from,
	const char *name)
{
	size_t at;
	size_t width;
	size_t after;
	size_t end;
	int blank;
	int same;

	/* Looks for "</name" followed by what ends a name. */
	width = strlen(name);
	for (at = from; at + 2U + width <= length; at++) {
		if (data[at] != '<' || data[at + 1U] != '/')
			continue;
		same = notes_word_same(data + at + 2U, width, name);
		if (same == 0)
			continue;
		after = at + 2U + width;
		if (after < length) {
			blank = notes_is_space((unsigned char)data[after]);
			if (blank == 0 && data[after] != '/' && data[after] != '>')
				continue;
		}

		/* The closing tag runs to its '>'. */
		end = notes_skip_to(data, length, after, ">");
		return end;
	}

	/* Never closed: the rest is hidden. */
	return length;
}
