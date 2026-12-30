/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading a pasted text.
 *
 * The text is decoded from UTF-8, full-width letters and the many spaces are
 * made plain, and then it is read into an empty expression item by item under
 * the rules of the keys.  Nothing is skipped that cannot be read, and nothing
 * the keys would change silently is taken: such a text is not read at all.
 * The text of calc_format_copy reads back to the same items.
 */

#include "paste.h"

#include <stdint.h>
#include <string.h>

/* The codes of the signs the reader looks at by name. */
#define PASTE_NO_BREAK_SPACE	0xa0U
#define PASTE_THIN_SPACE	0x2009U
#define PASTE_NARROW_SPACE	0x202fU
#define PASTE_WIDE_SPACE	0x3000U
#define PASTE_RAISED_1		0xb9U
#define PASTE_RAISED_2		0xb2U
#define PASTE_RAISED_3		0xb3U
#define PASTE_RAISED_0		0x2070U
#define PASTE_RAISED_4		0x2074U
#define PASTE_RAISED_9		0x2079U
#define PASTE_RAISED_MINUS	0x207bU
#define PASTE_ROOT		0x221aU
#define PASTE_PI		0x3c0U

/*
 * The state of one reading: the decoded text, how far it is read and the
 * expression it gives.  It lives only while calc_paste_read runs.
 */
struct paste_reader {
	uint32_t code[CALC_PASTE_MAX];	/* Spaces are ' ', line ends '\n'. */
	int count;
	int position;
	uint32_t point;			/* The language's point. */
	uint32_t group;			/* Its group mark; ' ' for a space. */
	struct calc_expression expression;
};

/*
 * One name or sign the reader knows besides the kinds' shown texts.
 */
struct paste_name {
	const char *word;	/* UTF-8, in small letters. */
	enum calc_kind kind;
	int call;		/* It must be followed by "(". */
};

/*
 * The names and signs written for the operators and functions.  It never
 * changes.
 */
static const struct paste_name paste_names[] = {
	{"*", CALC_MULTIPLY, 0},
	{"\xc2\xb7", CALC_MULTIPLY, 0},		/* the middle dot */
	{"\xe2\x8b\x85", CALC_MULTIPLY, 0},
	{"\xe2\x88\x99", CALC_MULTIPLY, 0},
	{"\xe2\x88\x97", CALC_MULTIPLY, 0},
	{"x", CALC_MULTIPLY, 0},
	{"\xe2\x9c\x95", CALC_MULTIPLY, 0},
	{"/", CALC_DIVIDE, 0},
	{"\xe2\x88\x95", CALC_DIVIDE, 0},
	{":", CALC_DIVIDE, 0},
	{"-", CALC_SUBTRACT, 0},
	{"\xe2\x80\x93", CALC_SUBTRACT, 0},
	{"\xe2\x80\x90", CALC_SUBTRACT, 0},
	{"\xe2\x80\x91", CALC_SUBTRACT, 0},
	{"pi", CALC_PI, 0},
	{"asin", CALC_ARCSIN, 1},
	{"acos", CALC_ARCCOS, 1},
	{"atan", CALC_ARCTAN, 1},
	{"arcsin", CALC_ARCSIN, 1},
	{"arccos", CALC_ARCCOS, 1},
	{"arctan", CALC_ARCTAN, 1},
	{"asinh", CALC_ARSINH, 1},
	{"acosh", CALC_ARCOSH, 1},
	{"atanh", CALC_ARTANH, 1},
	{"arsinh", CALC_ARSINH, 1},
	{"arcosh", CALC_ARCOSH, 1},
	{"artanh", CALC_ARTANH, 1},
	{"log2", CALC_LOG2, 1},
	{"log10", CALC_LOG, 1},
	{"lb", CALC_LOG2, 1},
	{"sqrt", CALC_SQUARE_ROOT, 1},
	{"cbrt", CALC_CUBE_ROOT, 1}
};

static int paste_decode(struct paste_reader *reader, const char *text, size_t length);
static size_t paste_decode_one(const unsigned char *bytes, size_t length, uint32_t *code);
static int paste_read_next(struct paste_reader *reader);
static int paste_read_number(struct paste_reader *reader);
static int paste_group(const struct paste_reader *reader, int position, int *after);
static int paste_read_exponent(struct paste_reader *reader, int *matched);
static int paste_read_raised(struct paste_reader *reader);
static int paste_read_name(struct paste_reader *reader, int *matched);
static int paste_read_root(struct paste_reader *reader, enum calc_kind kind);
static int paste_match(const struct paste_reader *reader, const char *word, int call, enum calc_kind kind);
static int paste_put(struct paste_reader *reader, enum calc_kind kind, unsigned detail);
static int paste_last_kind(const struct paste_reader *reader);
static int paste_is_digit(const struct paste_reader *reader, int position);
static int paste_raised_digit(uint32_t code);
static int paste_is_minus(uint32_t code);
static int paste_is_letter(const struct paste_reader *reader, int position);

/*
 * Reads a text as an expression.
 *
 * Returns 1 with the expression, its caret at the end, or 0 for a text that is
 * not wholly one, which leaves *expression as it was.
 */
int
calc_paste_read(
	struct calc_expression *expression,
	const char *text,
	size_t length,
	const struct calc_locale *locale)
{
	struct paste_reader reader;
	int taken;

	/* An empty or an overlong text is no expression. */
	if (length == 0 || length > CALC_PASTE_MAX)
		return 0;

	/* The language's signs; a group mark beyond ASCII is one of the spaces. */
	reader.point = (uint32_t)(unsigned char)locale->point[0];
	reader.group = (uint32_t)(unsigned char)locale->group[0];
	if (reader.group >= 0x80U)
		reader.group = ' ';

	/* Decodes the text into codes. */
	taken = paste_decode(&reader, text, length);
	if (taken == 0)
		return 0;

	/* Reads one thing after another until the end or a closing "=". */
	calc_expression_clear(&reader.expression);
	reader.position = 0;
	while (reader.position < reader.count) {
		/* Spaces and line ends part things and say nothing more. */
		if (reader.code[reader.position] == ' ' || reader.code[reader.position] == '\n') {
			reader.position++;
			continue;
		}

		/* A leading "=" is passed over; one after an expression ends it. */
		if (reader.code[reader.position] == '=') {
			if (reader.expression.count > 0)
				break;

			/* Passes it over. */
			reader.position++;
			continue;
		}

		/* Reads the next thing at this place. */
		taken = paste_read_next(&reader);
		if (taken == 0)
			return 0;
	}

	/* A text that put nothing in is no expression. */
	if (reader.expression.count == 0)
		return 0;

	/* Gives the expression read. */
	*expression = reader.expression;

	/* Succeeded: the text is an expression. */
	return 1;
}

/* Decodes the text into plain codes; 0 for a text that is not UTF-8. */
static int
paste_decode(
	struct paste_reader *reader,
	const char *text,
	size_t length)
{
	const unsigned char *bytes;
	size_t offset;
	size_t used;
	uint32_t code;

	/* Starts before the first byte. */
	bytes = (const unsigned char *)text;
	reader->count = 0;
	for (offset = 0; offset < length; offset += used) {
		used = paste_decode_one(bytes + offset, length - offset, &code);
		if (used == 0)
			return 0;

		/* Full-width signs stand for their ASCII ones. */
		if (code >= 0xff01U && code <= 0xff5eU)
			code -= 0xfee0U;

		/* Every space is a space, and every line end a line end. */
		if (code >= 0x0aU && code <= 0x0dU)
			code = '\n';

		/* Every other space is a space too. */
		if (code == 0x09U ||
		    code == PASTE_NO_BREAK_SPACE ||
		    code == PASTE_THIN_SPACE ||
		    code == PASTE_NARROW_SPACE ||
		    code == PASTE_WIDE_SPACE)
			code = ' ';

		/* Keeps the code. */
		reader->code[reader->count] = code;
		reader->count++;
	}

	/* Succeeded: the text is decoded. */
	return 1;
}

/* Decodes one UTF-8 sequence and gives its length, or 0 when it is not one. */
static size_t
paste_decode_one(
	const unsigned char *bytes,
	size_t length,
	uint32_t *code)
{
	uint32_t value;
	uint32_t least;
	size_t size;
	size_t i;

	/* The first byte tells the length and the least value of that length. */
	if (bytes[0] < 0x80U) {
		*code = bytes[0];
		return 1;
	} else if ((bytes[0] & 0xe0U) == 0xc0U) {
		size = 2;
		value = bytes[0] & 0x1fU;
		least = 0x80U;
	} else if ((bytes[0] & 0xf0U) == 0xe0U) {
		size = 3;
		value = bytes[0] & 0x0fU;
		least = 0x800U;
	} else if ((bytes[0] & 0xf8U) == 0xf0U) {
		size = 4;
		value = bytes[0] & 0x07U;
		least = 0x10000U;
	} else {
		return 0;
	}

	/* The continuation bytes. */
	if (size > length)
		return 0;

	/* Takes the six bits of each. */
	for (i = 1; i < size; i++) {
		if ((bytes[i] & 0xc0U) != 0x80U)
			return 0;

		/* Shifts its bits in. */
		value = (value << 6) | (bytes[i] & 0x3fU);
	}

	/* An overlong form, a surrogate or a value past the last is not taken. */
	if (value < least || value > 0x10ffffU)
		return 0;

	/* A surrogate is no character. */
	if (value >= 0xd800U && value <= 0xdfffU)
		return 0;

	/* Gives the code. */
	*code = value;

	/* Succeeded: one code is decoded. */
	return size;
}

/* Reads the next thing that starts at a character that is no space. */
static int
paste_read_next(
	struct paste_reader *reader)
{
	uint32_t code;
	int matched;
	int taken;
	int raised;

	/* A number, its point or its group. */
	code = reader->code[reader->position];
	taken = paste_is_digit(reader, reader->position);
	if (taken != 0 || code == reader->point) {
		taken = paste_read_number(reader);
		return taken;
	}

	/* An "e" right after a number may start its power of ten. */
	if (code == 'e' || code == 'E') {
		taken = paste_read_exponent(reader, &matched);
		if (matched != 0)
			return taken;
	}

	/* The names and signs, then raised digits, which some names begin with. */
	taken = paste_read_name(reader, &matched);
	if (matched != 0)
		return taken;

	/* A raised digit or minus is a square or a power. */
	raised = paste_raised_digit(code);
	if (raised >= 0 || code == PASTE_RAISED_MINUS) {
		taken = paste_read_raised(reader);
		return taken;
	}

	/* Anything else but the constant "e" cannot be read. */
	if (code != 'e' && code != 'E')
		return 0;

	/* Puts the constant. */
	reader->position++;
	taken = paste_put(reader, CALC_EULER, 0U);
	if (taken == 0)
		return 0;

	/* Succeeded: the constant is read. */
	return 1;
}

/* Reads a number's digits and point, taking the group marks between them. */
static int
paste_read_number(
	struct paste_reader *reader)
{
	int last;
	int count;
	int fraction;
	int group_digits;
	int grouped;
	int after;
	int taken;
	int digit;
	uint32_t code;
	uint32_t before;

	/* A space does not join two parts of a number. */
	last = paste_last_kind(reader);
	if (reader->position > 0 &&
	    (last == CALC_DIGIT ||
	     last == CALC_POINT)) {
		before = reader->code[reader->position - 1];
		if (before == ' ' || before == '\n')
			return 0;
	}

	/* The digits of an exponent, signed or not, are never grouped. */
	fraction = 0;
	count = reader->expression.count;
	if (last == CALC_EXPONENT)
		fraction = 1;

	/* So are the digits after an exponent's sign. */
	if ((last == CALC_ADD || last == CALC_SUBTRACT) &&
	    count > 1 &&
	    reader->expression.items[count - 2].kind == CALC_EXPONENT)
		fraction = 1;
	group_digits = 0;

	/* Takes digits, the point and the group marks. */
	while (reader->position < reader->count) {
		code = reader->code[reader->position];
		digit = paste_is_digit(reader, reader->position);
		if (digit != 0) {
			taken = paste_put(reader, CALC_DIGIT, code - '0');
			if (taken == 0)
				return 0;

			/* Counts the digit of the group. */
			group_digits++;
			reader->position++;
			continue;
		}

		/* The point ends the integer part. */
		if (code == reader->point) {
			taken = paste_put(reader, CALC_POINT, 0U);
			if (taken == 0)
				return 0;

			/* Digits after the point are not grouped. */
			fraction = 1;
			reader->position++;
			continue;
		}

		/* A group mark, or spaces, before exactly three digits joins them. */
		if (code != ' ' && code != reader->group)
			break;

		/* Looks at the three digits the mark would stand before. */
		grouped = paste_group(reader, reader->position, &after);
		if (grouped != 0 &&
		    fraction == 0 &&
		    group_digits > 0 &&
		    group_digits <= 3) {
			reader->position = after;
			group_digits = 0;
			continue;
		}

		/* Spaces that do not group end the number; a mark that does not is wrong. */
		if (code != ' ')
			return 0;

		/* A space ends the number. */
		break;
	}

	/* Succeeded: the number is read. */
	return 1;
}

/* Tells whether a group mark or spaces at a position stand before exactly three digits. */
static int
paste_group(
	const struct paste_reader *reader,
	int position,
	int *after)
{
	int next;
	int digit;
	int i;

	/* One mark, or a run of spaces. */
	next = position;
	if (reader->code[next] == ' ') {
		while (next < reader->count && reader->code[next] == ' ')
			next++;
	} else {
		next++;
	}

	/* Three digits, and no fourth. */
	for (i = 0; i < 3; i++) {
		digit = paste_is_digit(reader, next + i);
		if (digit == 0)
			return 0;
	}

	/* Looks for a fourth digit. */
	digit = paste_is_digit(reader, next + 3);
	if (digit != 0)
		return 0;

	/* Gives where the group starts. */
	*after = next;

	/* Succeeded: it is a group. */
	return 1;
}

/* Reads "e" as a power of ten when digits follow it right after a number. */
static int
paste_read_exponent(
	struct paste_reader *reader,
	int *matched)
{
	int last;
	int next;
	int digit;
	int minus;
	int sign;
	int taken;
	uint32_t before;
	uint32_t code;

	/* It must touch the number before it. */
	*matched = 0;
	if (reader->position == 0)
		return 1;

	/* A power of ten follows only a digit or a point. */
	last = paste_last_kind(reader);
	if (last != CALC_DIGIT && last != CALC_POINT)
		return 1;

	/* A space between them parts the "e" from the number. */
	before = reader->code[reader->position - 1];
	if (before == ' ' || before == '\n')
		return 1;

	/* Digits, or a sign and digits, must follow. */
	next = reader->position + 1;
	sign = -1;
	if (next < reader->count) {
		code = reader->code[next];
		minus = paste_is_minus(code);
		if (code == '+')
			sign = CALC_ADD;

		/* Or a minus. */
		if (minus != 0)
			sign = CALC_SUBTRACT;

		/* The digits start past the sign. */
		if (sign >= 0)
			next++;
	}

	/* Looks for the first digit of the power. */
	digit = paste_is_digit(reader, next);
	if (digit == 0)
		return 1;

	/* The mark and the sign; the digits are read as a number after them. */
	*matched = 1;
	taken = paste_put(reader, CALC_EXPONENT, 0U);
	if (taken == 0)
		return 0;

	/* Puts the sign, if the text wrote one. */
	if (sign >= 0) {
		taken = paste_put(reader, (enum calc_kind)sign, 0U);
		if (taken == 0)
			return 0;
	}

	/* The digits are read from here. */
	reader->position = next;

	/* Succeeded: the power's mark is read. */
	return 1;
}

/* Reads a run of raised digits as a square or a power. */
static int
paste_read_raised(
	struct paste_reader *reader)
{
	int digits[CALC_ITEMS_MAX];
	int count;
	int negative;
	int digit;
	int position;
	int taken;
	int i;

	/* A raised minus may start the run. */
	position = reader->position;
	negative = 0;
	if (reader->code[position] == PASTE_RAISED_MINUS) {
		negative = 1;
		position++;
	}

	/* The digits, up to a raised 3 that starts a cube root. */
	count = 0;
	while (position < reader->count && count < CALC_ITEMS_MAX) {
		digit = paste_raised_digit(reader->code[position]);
		if (digit < 0)
			break;

		/* A raised 3 before the root sign belongs to the cube root. */
		if (reader->code[position] == PASTE_RAISED_3 &&
		    position + 1 < reader->count &&
		    reader->code[position + 1] == PASTE_ROOT)
			break;
		digits[count] = digit;
		count++;
		position++;
	}

	/* A raised minus alone is no power. */
	if (count == 0)
		return 0;

	/* Takes the run. */
	reader->position = position;

	/* A single raised 2 is a square. */
	if (negative == 0 &&
	    count == 1 &&
	    digits[0] == 2) {
		taken = paste_put(reader, CALC_SQUARE, 0U);
		return taken;
	}

	/* Anything else is a power. */
	taken = paste_put(reader, CALC_POWER, 0U);
	if (taken != 0 && negative != 0)
		taken = paste_put(reader, CALC_SUBTRACT, 0U);

	/* Puts the digits of the power. */
	for (i = 0; taken != 0 && i < count; i++)
		taken = paste_put(reader, CALC_DIGIT, (unsigned)digits[i]);

	/* An item the keys refused stops the reading. */
	if (taken == 0)
		return 0;

	/* Succeeded: the power is read. */
	return 1;
}

/* Reads the longest name or sign at the position, if one matches. */
static int
paste_read_name(
	struct paste_reader *reader,
	int *matched)
{
	enum calc_kind kind;
	enum calc_kind found;
	const char *word;
	int best;
	int length;
	int call;
	int opens;
	int last;
	int ends;
	int taken;
	size_t i;

	/* The longest of the kinds' shown texts, but for those read elsewhere. */
	best = 0;
	found = CALC_DIGIT;
	for (kind = CALC_ADD; kind < CALC_KINDS; kind++) {
		word = calc_kind_shown(kind);
		if (word[0] == '\0' ||
		    kind == CALC_EULER ||
		    kind == CALC_SQUARE)
			continue;

		/* A function takes its "(" with it. */
		opens = calc_kind_opens(kind);
		call = 0;
		if (opens != 0 && kind != CALC_OPEN)
			call = 1;

		/* Keeps the longest match. */
		length = paste_match(reader, word, call, kind);
		if (length > best) {
			best = length;
			found = kind;
		}
	}

	/* And of the other names. */
	for (i = 0; i < sizeof(paste_names) / sizeof(paste_names[0]); i++) {
		length = paste_match(reader, paste_names[i].word, paste_names[i].call, paste_names[i].kind);
		if (length > best) {
			best = length;
			found = paste_names[i].kind;
		}
	}

	/* Nothing matched: something else may read it. */
	*matched = 0;
	if (best == 0)
		return 1;

	/* Takes the matched codes. */
	*matched = 1;
	reader->position += best;

	/* A root sign with no parenthesis takes the number or pi after it. */
	if ((found == CALC_SQUARE_ROOT || found == CALC_CUBE_ROOT) &&
	    reader->code[reader->position - 1] != '(') {
		taken = paste_read_root(reader, found);
		return taken;
	}

	/* A plus that no operand stands before says nothing. */
	if (found == CALC_ADD) {
		last = paste_last_kind(reader);
		ends = 0;
		if (last >= 0)
			ends = calc_kind_ends((enum calc_kind)last);

		/* A plus with no operand before it is passed over. */
		if (ends == 0)
			return 1;
	}

	/* Puts the item the name stands for. */
	taken = paste_put(reader, found, 0U);
	if (taken == 0)
		return 0;

	/* Succeeded: the name is read. */
	return 1;
}

/* Reads what a bare root sign stands over, and closes it. */
static int
paste_read_root(
	struct paste_reader *reader,
	enum calc_kind kind)
{
	int digit;
	int taken;
	uint32_t code;

	/* The root opens as its function. */
	taken = paste_put(reader, kind, 0U);
	if (taken == 0)
		return 0;

	/* Passes the spaces before what the root covers. */
	while (reader->position < reader->count && reader->code[reader->position] == ' ')
		reader->position++;

	/* A root sign at the end covers nothing. */
	if (reader->position >= reader->count)
		return 0;

	/* A number or pi is all it covers. */
	code = reader->code[reader->position];
	digit = paste_is_digit(reader, reader->position);
	if (digit != 0 || code == reader->point) {
		taken = paste_read_number(reader);
	} else if (code == PASTE_PI) {
		reader->position++;
		taken = paste_put(reader, CALC_PI, 0U);
	} else {
		return 0;
	}

	/* Stops where the keys would not take what was read. */
	if (taken == 0)
		return 0;

	/* Closes the root's parenthesis. */
	taken = paste_put(reader, CALC_CLOSE, 0U);
	if (taken == 0)
		return 0;

	/* Succeeded: the root and what it covers are read. */
	return 1;
}

/*
 * Gives how many codes a word matches at the position, or 0.  A call's "(" is
 * part of the match, after any spaces; a root sign also matches without one.  A
 * name of letters is not followed by another letter, and "x" stands between no
 * letters.
 */
static int
paste_match(
	const struct paste_reader *reader,
	const char *word,
	int call,
	enum calc_kind kind)
{
	uint32_t wanted;
	uint32_t code;
	size_t bytes;
	size_t used;
	size_t length;
	int position;
	int next;
	int letter;
	int is_root;
	int order;

	/* A call's word is compared without its "(". */
	length = strlen(word);
	if (call != 0 && word[length - 1] == '(')
		length--;

	/* Each code of the word, the text's capital letters taken as small. */
	position = reader->position;
	for (used = 0; used < length; used += bytes) {
		bytes = paste_decode_one((const unsigned char *)word + used, length - used, &wanted);
		if (bytes == 0 || position >= reader->count)
			return 0;

		/* Takes the text's code at this place. */
		code = reader->code[position];
		if (code >= 'A' && code <= 'Z')
			code += 'a' - 'A';

		/* The word does not match a different code. */
		if (code != wanted)
			return 0;

		/* Moves past it. */
		position++;
	}

	/* A call needs its "(", which a root sign may do without. */
	if (call != 0) {
		next = position;
		while (next < reader->count && reader->code[next] == ' ')
			next++;

		/* The "(" may stand after spaces. */
		if (next < reader->count && reader->code[next] == '(')
			return next + 1 - reader->position;

		/* A root sign may stand without one. */
		is_root = 0;
		if (kind == CALC_SQUARE_ROOT || kind == CALC_CUBE_ROOT)
			is_root = 1;

		/* Its match ends at the sign. */
		if (is_root != 0 && reader->code[position - 1] == PASTE_ROOT)
			return position - reader->position;

		/* A call with no "(" is no match. */
		return 0;
	}

	/* A word of letters ends where the letters end. */
	letter = paste_is_letter(reader, position - 1);
	if (letter != 0) {
		letter = paste_is_letter(reader, position);
		if (letter != 0)
			return 0;
	}

	/* "x" is a times sign only between no letters. */
	order = strcmp(word, "x");
	if (order == 0) {
		letter = paste_is_letter(reader, reader->position - 1);
		if (letter != 0)
			return 0;
	}

	/* Succeeded: the word matches. */
	return position - reader->position;
}

/* Puts an item at the end, unless the keys would refuse it or change another. */
static int
paste_put(
	struct paste_reader *reader,
	enum calc_kind kind,
	unsigned detail)
{
	struct calc_expression *expression;
	int before;
	int changed;
	int last;

	/* A minus written after a plus stays beside it, where the keys would replace the plus. */
	expression = &reader->expression;
	last = paste_last_kind(reader);
	if (kind == CALC_SUBTRACT && last == CALC_ADD) {
		if (expression->count >= CALC_ITEMS_MAX)
			return 0;

		/* Puts the minus after the plus. */
		expression->items[expression->count].kind = CALC_SUBTRACT;
		expression->items[expression->count].detail = 0;
		expression->count++;
		expression->caret = expression->count;

		/* Succeeded: the minus follows the plus. */
		return 1;
	}

	/* Anything taken must be added whole, one item more. */
	before = expression->count;
	changed = calc_expression_insert(expression, kind, detail);
	if (changed == 0 || expression->count != before + 1)
		return 0;

	/* Succeeded: the item is at the end. */
	return 1;
}

/* Gives the kind of the last item read, or -1. */
static int
paste_last_kind(
	const struct paste_reader *reader)
{
	/* Nothing is read yet. */
	if (reader->expression.count == 0)
		return -1;

	/* Succeeded: the last item's kind. */
	return reader->expression.items[reader->expression.count - 1].kind;
}

/* Tells whether the code at a position is an ASCII digit. */
static int
paste_is_digit(
	const struct paste_reader *reader,
	int position)
{
	/* Past the end there is none. */
	if (position < 0 || position >= reader->count)
		return 0;

	/* Only the ASCII digits are read as digits. */
	if (reader->code[position] < '0' || reader->code[position] > '9')
		return 0;

	/* Succeeded: it is a digit. */
	return 1;
}

/* Gives the value of a raised digit, or -1. */
static int
paste_raised_digit(
	uint32_t code)
{
	/* 1, 2 and 3 stand apart from the others. */
	if (code == PASTE_RAISED_1)
		return 1;

	/* A raised 2. */
	if (code == PASTE_RAISED_2)
		return 2;

	/* A raised 3. */
	if (code == PASTE_RAISED_3)
		return 3;

	/* The raised 0 stands before the others. */
	if (code == PASTE_RAISED_0)
		return 0;

	/* The raised 4 to 9 are in order. */
	if (code >= PASTE_RAISED_4 && code <= PASTE_RAISED_9)
		return (int)(code - PASTE_RAISED_4) + 4;

	/* Not a raised digit. */
	return -1;
}

/* Tells whether a code is written for a minus. */
static int
paste_is_minus(
	uint32_t code)
{
	/* The hyphen, the minus sign and the dashes used for it. */
	if (code == '-' ||
	    code == 0x2212U ||
	    code == 0x2013U ||
	    code == 0x2010U ||
	    code == 0x2011U)
		return 1;

	/* Succeeded: it is none of them. */
	return 0;
}

/* Tells whether the code at a position is an ASCII letter. */
static int
paste_is_letter(
	const struct paste_reader *reader,
	int position)
{
	uint32_t code;

	/* Past either end there is none. */
	if (position < 0 || position >= reader->count)
		return 0;

	/* Takes the code. */
	code = reader->code[position];
	if ((code >= 'a' && code <= 'z') ||
	    (code >= 'A' && code <= 'Z'))
		return 1;

	/* Succeeded: it is no letter. */
	return 0;
}
