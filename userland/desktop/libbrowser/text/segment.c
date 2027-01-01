/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The segments of a text: grapheme clusters (grapheme.c), words and
 * sentences by the rules of UAX #29, and the parts a line may break between
 * (linebreak.c).  A segment is found by walking forward
 * from the boundary it starts at, keeping the little of what came before
 * that the rules look at, and reading ahead only where a rule needs the
 * character after.
 *
 * Words are found as web browsers find them, except that no dictionary is
 * used: a run of ideographs, of Hiragana or of the letters of a script
 * written without spaces (Thai, Lao, Khmer, Myanmar and the like) is one
 * word, where a browser with a dictionary divides it.
 */

#include "text/segment.h"

#include "text/grapheme.h"
#include "text/text.h"

/* The mark that lengthens a vowel, a Katakana character that Hiragana takes too. */
#define SEGMENT_LONG_VOWEL	0x30fcU

/* A value no table holds: no character. */
#define SEGMENT_NONE		0xffU

/* What a walk over a word remembers: the values of the two last characters that rules look at. */
struct segment_word {
	unsigned previous;
	unsigned before;
	unsigned raw;           /* the value of the character right before, whatever it is */
	unsigned regional_odd;  /* the regional indicators at the end are an odd number */
};

/* Where a walk over a sentence is after a full stop or another terminator. */
enum segment_stage {
	SEGMENT_STAGE_TERMINATOR = 0,  /* right after it */
	SEGMENT_STAGE_CLOSE,           /* after closing punctuation */
	SEGMENT_STAGE_SPACE            /* after spaces */
};

/* What a walk over a sentence remembers. */
struct segment_sentence {
	unsigned previous;     /* the value of the last character rules look at */
	unsigned raw;          /* the value of the character right before */
	unsigned terminator;   /* TEXT_SB_ATERM or TEXT_SB_STERM, or 0 */
	unsigned stage;        /* enum segment_stage */
	unsigned after_cased;  /* an upper or lower case letter stands before the terminator */
};

static unsigned segment_value(const struct text_segment_range *ranges, size_t count, uint32_t c);
static size_t segment_word_end(const uint16_t *text, size_t length, size_t offset, int *word_like);
static int segment_word_joins(const uint16_t *text, size_t length, size_t after, const struct segment_word *walk, unsigned value);
static unsigned segment_word_ahead(const uint16_t *text, size_t length, size_t offset);
static int segment_word_like(unsigned value);
static int segment_letter(unsigned value);
static size_t segment_sentence_end(const uint16_t *text, size_t length, size_t offset);
static int segment_sentence_joins(const uint16_t *text, size_t length, size_t offset, const struct segment_sentence *walk, unsigned value);
static int segment_sentence_lower_follows(const uint16_t *text, size_t length, size_t offset);
static void segment_sentence_add(struct segment_sentence *walk, unsigned value);
static size_t segment_line_end(const uint16_t *text, size_t length, size_t offset, int *forced);
static int segment_line_break(uint32_t c);

/*
 * Gives the end of the segment that starts at a boundary of a text, and
 * whether a word holds a letter, a digit or an ideograph, or a line break
 * ends a line's part.
 */
size_t
text_segment_end(
	const uint16_t *text,
	size_t length,
	size_t offset,
	enum text_segment_kind kind,
	int *word_like)
{
	/* A sentence and a cluster hold no word. */
	*word_like = 0;
	switch (kind) {
	case TEXT_SEGMENT_WORD:
		return segment_word_end(text, length, offset, word_like);
	case TEXT_SEGMENT_SENTENCE:
		return segment_sentence_end(text, length, offset);
	case TEXT_SEGMENT_LINE:
		return segment_line_end(text, length, offset, word_like);
	case TEXT_SEGMENT_GRAPHEME:
		break;
	}

	/* Succeeded: the end of the grapheme cluster. */
	return text_cluster_end(text, length, offset);
}

/* Finds the value of a code point in a table; Other when it is not there. */
static unsigned
segment_value(
	const struct text_segment_range *ranges,
	size_t count,
	uint32_t c)
{
	size_t low;
	size_t high;
	size_t middle;

	low = 0;
	high = count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (c < ranges[middle].first) {
			high = middle;
		} else if (c > ranges[middle].last) {
			low = middle + 1U;
		} else {
			return ranges[middle].value;
		}
	}
	return 0;
}

/* Finds where the word that starts at a boundary ends (WB3 to WB999). */
static size_t
segment_word_end(
	const uint16_t *text,
	size_t length,
	size_t offset,
	int *word_like)
{
	struct segment_word walk;
	uint32_t c;
	size_t end;
	size_t used;
	unsigned value;
	int joins;
	int pictographic;
	int like;

	/* The first character starts the word. */
	used = wb_utf16_decode(text + offset, length - offset, &c);
	value = segment_value(text_word_ranges, text_word_range_count, c);
	walk.previous = value;
	walk.before = SEGMENT_NONE;
	walk.raw = value;
	walk.regional_odd = 0;
	if (value == TEXT_WB_RI)
		walk.regional_odd = 1;
	like = segment_word_like(value);
	*word_like |= like;
	end = offset + used;

	/* Each character after it either continues it or ends it. */
	while (end < length) {
		used = wb_utf16_decode(text + end, length - end, &c);
		value = segment_value(text_word_ranges, text_word_range_count, c);

		/* WB3: a carriage return and a line feed are one; WB3a and WB3b: a line break is a word of its own. */
		if (walk.raw == TEXT_WB_CR && value == TEXT_WB_LF) {
			walk.raw = value;
			end += used;
			continue;
		}
		if (walk.raw == TEXT_WB_CR || walk.raw == TEXT_WB_LF || walk.raw == TEXT_WB_NEWLINE)
			break;
		if (value == TEXT_WB_CR || value == TEXT_WB_LF || value == TEXT_WB_NEWLINE)
			break;

		/* WB3c: an emoji joined by a zero width joiner; WB3d: spaces stay together. */
		joins = 0;
		if (walk.raw == TEXT_WB_ZWJ) {
			pictographic = text_grapheme_pictographic(c);
			joins = pictographic;
		}
		if (walk.raw == TEXT_WB_WSEGSPACE && value == TEXT_WB_WSEGSPACE)
			joins = 1;

		/* WB4: a mark, a format character or a joiner stays with the character before. */
		if (!joins && (value == TEXT_WB_EXTEND || value == TEXT_WB_FORMAT || value == TEXT_WB_ZWJ)) {
			walk.raw = value;
			end += used;
			continue;
		}

		/* A long vowel mark after Hiragana belongs to the Hiragana. */
		if (c == SEGMENT_LONG_VOWEL && walk.previous == TEXT_WB_HIRAGANA)
			value = TEXT_WB_HIRAGANA;

		/* The rules on the characters that count. */
		if (!joins)
			joins = segment_word_joins(text, length, end + used, &walk, value);
		if (!joins)
			break;

		/* The character is the word's, and counts. */
		walk.before = walk.previous;
		walk.previous = value;
		walk.raw = value;
		if (value == TEXT_WB_RI)
			walk.regional_odd ^= 1U;
		else
			walk.regional_odd = 0;
		like = segment_word_like(value);
		*word_like |= like;
		end += used;
	}

	/* Succeeded: where the next word starts. */
	return end;
}

/*
 * Tells whether a character of the given value continues a word, by the
 * rules from WB5 on; after is where the text goes on after the character.
 */
static int
segment_word_joins(
	const uint16_t *text,
	size_t length,
	size_t after,
	const struct segment_word *walk,
	unsigned value)
{
	unsigned previous;
	unsigned before;
	unsigned next;
	int letter;
	int letter_before;
	int letter_next;
	int quote_like;
	int middle_letter;
	int middle_number;

	previous = walk->previous;
	before = walk->before;
	letter = segment_letter(value);
	letter_before = segment_letter(before);
	quote_like = 0;
	if (value == TEXT_WB_MIDNUMLET || value == TEXT_WB_SINGLE_QUOTE)
		quote_like = 1;
	middle_letter = quote_like;
	if (value == TEXT_WB_MIDLETTER)
		middle_letter = 1;
	middle_number = quote_like;
	if (value == TEXT_WB_MIDNUM)
		middle_number = 1;

	/* WB5, WB9 and WB10: letters and digits. */
	if (segment_letter(previous)) {
		if (letter || value == TEXT_WB_NUMERIC)
			return 1;
	}
	if (previous == TEXT_WB_NUMERIC) {
		if (letter || value == TEXT_WB_NUMERIC)
			return 1;
	}

	/* WB6 and WB7b: a letter, then punctuation that a letter follows. */
	if (segment_letter(previous) && middle_letter) {
		next = segment_word_ahead(text, length, after);
		letter_next = segment_letter(next);
		if (letter_next)
			return 1;
	}
	if (previous == TEXT_WB_HEBREW_LETTER && value == TEXT_WB_DOUBLE_QUOTE) {
		next = segment_word_ahead(text, length, after);
		if (next == TEXT_WB_HEBREW_LETTER)
			return 1;
	}

	/* WB7 and WB7c: the letter after such punctuation. */
	if (letter && letter_before) {
		if (previous == TEXT_WB_MIDLETTER || previous == TEXT_WB_MIDNUMLET || previous == TEXT_WB_SINGLE_QUOTE)
			return 1;
	}
	if (value == TEXT_WB_HEBREW_LETTER && previous == TEXT_WB_DOUBLE_QUOTE && before == TEXT_WB_HEBREW_LETTER)
		return 1;

	/* WB7a. */
	if (previous == TEXT_WB_HEBREW_LETTER && value == TEXT_WB_SINGLE_QUOTE)
		return 1;

	/* WB11: digits after punctuation between digits. */
	if (value == TEXT_WB_NUMERIC && before == TEXT_WB_NUMERIC) {
		if (previous == TEXT_WB_MIDNUM || previous == TEXT_WB_MIDNUMLET || previous == TEXT_WB_SINGLE_QUOTE)
			return 1;
	}

	/* WB12: a digit, then punctuation that a digit follows. */
	if (previous == TEXT_WB_NUMERIC && middle_number) {
		next = segment_word_ahead(text, length, after);
		if (next == TEXT_WB_NUMERIC)
			return 1;
	}

	/* WB13, WB13a and WB13b: Katakana, and the characters that join words such as the low line. */
	if (previous == TEXT_WB_KATAKANA && value == TEXT_WB_KATAKANA)
		return 1;
	if (value == TEXT_WB_EXTENDNUMLET) {
		if (segment_letter(previous) || previous == TEXT_WB_NUMERIC || previous == TEXT_WB_KATAKANA ||
		    previous == TEXT_WB_EXTENDNUMLET)
			return 1;
	}
	if (previous == TEXT_WB_EXTENDNUMLET) {
		if (letter || value == TEXT_WB_NUMERIC || value == TEXT_WB_KATAKANA)
			return 1;
	}

	/* WB15 and WB16: regional indicators pair up. */
	if (previous == TEXT_WB_RI && value == TEXT_WB_RI && walk->regional_odd != 0U)
		return 1;

	/* Without a dictionary, a run of one script written without spaces is a word. */
	if (previous == value && (value == TEXT_WB_HAN || value == TEXT_WB_HIRAGANA || value == TEXT_WB_SA))
		return 1;

	/* WB999: anything else starts a word. */
	return 0;
}

/* The value of the next character from offset that rules look at (WB4 skips the others), or SEGMENT_NONE at the end. */
static unsigned
segment_word_ahead(
	const uint16_t *text,
	size_t length,
	size_t offset)
{
	uint32_t c;
	size_t used;
	unsigned value;

	while (offset < length) {
		used = wb_utf16_decode(text + offset, length - offset, &c);
		value = segment_value(text_word_ranges, text_word_range_count, c);
		if (value != TEXT_WB_EXTEND && value != TEXT_WB_FORMAT && value != TEXT_WB_ZWJ)
			return value;
		offset += used;
	}
	return SEGMENT_NONE;
}

/* Tells whether a character makes the word it is in one of letters, digits or ideographs. */
static int
segment_word_like(
	unsigned value)
{
	int letter;

	letter = segment_letter(value);
	if (letter)
		return 1;
	switch (value) {
	case TEXT_WB_NUMERIC:
	case TEXT_WB_KATAKANA:
	case TEXT_WB_HAN:
	case TEXT_WB_HIRAGANA:
	case TEXT_WB_SA:
		return 1;
	default:
		return 0;
	}
}

/* Tells whether a value is a letter's (the AHLetter of the rules). */
static int
segment_letter(
	unsigned value)
{
	/* The two letter values. */
	if (value == TEXT_WB_ALETTER || value == TEXT_WB_HEBREW_LETTER)
		return 1;
	return 0;
}

/* Finds where the sentence that starts at a boundary ends (SB3 to SB998). */
static size_t
segment_sentence_end(
	const uint16_t *text,
	size_t length,
	size_t offset)
{
	struct segment_sentence walk;
	uint32_t c;
	size_t end;
	size_t used;
	unsigned value;
	int joins;

	/* The first character starts the sentence. */
	used = wb_utf16_decode(text + offset, length - offset, &c);
	value = segment_value(text_sentence_ranges, text_sentence_range_count, c);
	walk.previous = SEGMENT_NONE;
	walk.raw = value;
	walk.terminator = 0;
	walk.stage = SEGMENT_STAGE_TERMINATOR;
	walk.after_cased = 0;
	segment_sentence_add(&walk, value);
	end = offset + used;

	/* Each character after it either continues it or ends it. */
	while (end < length) {
		used = wb_utf16_decode(text + end, length - end, &c);
		value = segment_value(text_sentence_ranges, text_sentence_range_count, c);

		/* SB3: a carriage return and a line feed are one; SB4: a paragraph ends the sentence. */
		if (walk.raw == TEXT_SB_CR && value == TEXT_SB_LF) {
			walk.raw = value;
			end += used;
			continue;
		}
		if (walk.raw == TEXT_SB_SEP || walk.raw == TEXT_SB_CR || walk.raw == TEXT_SB_LF)
			break;

		/* SB5: a mark or a format character stays with the character before. */
		if (value == TEXT_SB_EXTEND || value == TEXT_SB_FORMAT) {
			walk.raw = value;
			end += used;
			continue;
		}

		/* The rules after a terminator; without one, nothing ends the sentence. */
		if (walk.terminator != 0U) {
			joins = segment_sentence_joins(text, length, end, &walk, value);
			if (!joins)
				break;
		}

		walk.raw = value;
		segment_sentence_add(&walk, value);
		end += used;
	}

	/* Succeeded: where the next sentence starts. */
	return end;
}

/*
 * Tells whether a character at offset continues a sentence that has had a
 * terminator (SB6 to SB11).
 */
static int
segment_sentence_joins(
	const uint16_t *text,
	size_t length,
	size_t offset,
	const struct segment_sentence *walk,
	unsigned value)
{
	int lower;
	int paragraph;

	paragraph = 0;
	if (value == TEXT_SB_SEP || value == TEXT_SB_CR || value == TEXT_SB_LF)
		paragraph = 1;

	/* SB8a: a comma or another terminator goes on. */
	if (value == TEXT_SB_SCONTINUE || value == TEXT_SB_ATERM || value == TEXT_SB_STERM)
		return 1;

	/* SB9 and SB10: closing punctuation before spaces, then spaces and the end of the paragraph. */
	if (value == TEXT_SB_CLOSE && walk->stage != SEGMENT_STAGE_SPACE)
		return 1;
	if (value == TEXT_SB_SP || paragraph)
		return 1;

	/* The rest of the rules are of a full stop only. */
	if (walk->terminator != TEXT_SB_ATERM)
		return 0;

	/* SB6 and SB7: a number (3.14), or a capital right after the full stop of an abbreviation (U.S). */
	if (walk->stage == SEGMENT_STAGE_TERMINATOR) {
		if (value == TEXT_SB_NUMERIC)
			return 1;
		if (value == TEXT_SB_UPPER && walk->after_cased != 0U)
			return 1;
	}

	/* SB8: a full stop that a lower case letter follows does not end a sentence. */
	lower = segment_sentence_lower_follows(text, length, offset);
	if (lower)
		return 1;

	/* SB11: the terminator ends the sentence. */
	return 0;
}

/*
 * Tells whether the first letter, paragraph end or terminator from offset on
 * is a lower case letter.
 */
static int
segment_sentence_lower_follows(
	const uint16_t *text,
	size_t length,
	size_t offset)
{
	uint32_t c;
	size_t used;
	unsigned value;

	while (offset < length) {
		used = wb_utf16_decode(text + offset, length - offset, &c);
		value = segment_value(text_sentence_ranges, text_sentence_range_count, c);
		switch (value) {
		case TEXT_SB_LOWER:
			return 1;
		case TEXT_SB_OLETTER:
		case TEXT_SB_UPPER:
		case TEXT_SB_SEP:
		case TEXT_SB_CR:
		case TEXT_SB_LF:
		case TEXT_SB_STERM:
		case TEXT_SB_ATERM:
			return 0;
		default:
			break;
		}
		offset += used;
	}
	return 0;
}

/* Adds a character that counts to what a walk over a sentence remembers. */
static void
segment_sentence_add(
	struct segment_sentence *walk,
	unsigned value)
{
	if (value == TEXT_SB_ATERM || value == TEXT_SB_STERM) {
		walk->after_cased = 0;
		if (walk->previous == TEXT_SB_UPPER || walk->previous == TEXT_SB_LOWER)
			walk->after_cased = 1;
		walk->terminator = value;
		walk->stage = SEGMENT_STAGE_TERMINATOR;
	} else if (value == TEXT_SB_CLOSE && walk->terminator != 0U && walk->stage != SEGMENT_STAGE_SPACE) {
		walk->stage = SEGMENT_STAGE_CLOSE;
	} else if (value == TEXT_SB_SP && walk->terminator != 0U) {
		walk->stage = SEGMENT_STAGE_SPACE;
	} else {
		walk->terminator = 0;
	}
	walk->previous = value;
}

/*
 * Finds where a line may or must break next after an offset, and whether it
 * must (a line break character stands before the end).  White space stays at
 * the end of the part before it, and a grapheme cluster is never divided.
 */
static size_t
segment_line_end(
	const uint16_t *text,
	size_t length,
	size_t offset,
	int *forced)
{
	uint32_t c;
	uint32_t following;
	uint32_t previous;
	size_t used;
	size_t end;
	int blank;
	int breaks;

	*forced = 0;
	previous = 0U;
	while (offset < length) {
		/* The cluster's first character: a line break ends the part, and so does a carriage return with the line feed after it. */
		(void)wb_utf16_decode(text + offset, length - offset, &c);
		breaks = segment_line_break(c);
		if (breaks) {
			offset++;
			if (c == 0x0dU && offset < length && text[offset] == 0x0aU)
				offset++;
			*forced = 1;
			return offset;
		}

		/* The cluster stays whole; the rules see all its characters (a flag is two of them). */
		end = text_cluster_end(text, length, offset);
		while (offset < end) {
			offset += (size_t)wb_utf16_decode(text + offset, end - offset, &c);
			previous = text_break_previous(previous, c);
		}
		if (offset >= length)
			break;

		/* No line breaks before white space or a line break. */
		used = (size_t)wb_utf16_decode(text + offset, length - offset, &following);
		blank = text_is_space(following);
		if (blank)
			continue;
		breaks = segment_line_break(following);
		if (breaks)
			continue;

		/* A line breaks after a solidus before a letter (UAX #14 SY), where CSS's rules keep the two together. */
		if (c == '/' && ((following | 0x20U) >= 'a' && (following | 0x20U) <= 'z'))
			return offset;

		/* What the rules say of the two characters. */
		following = text_break_next(following, text + offset + used, length - offset - used);
		breaks = text_break_between(previous, following, 0);
		if (breaks)
			return offset;
	}

	/* The text's end. */
	return length;
}

/* Tells whether a line always breaks after a character (UAX #14 BK, CR, LF and NL). */
static int
segment_line_break(
	uint32_t c)
{
	/* The control characters from the line feed to the carriage return, NEL, and the two separators. */
	if (c >= 0x0aU && c <= 0x0dU)
		return 1;
	if (c == 0x85U || c == 0x2028U || c == 0x2029U)
		return 1;

	/* Any other character. */
	return 0;
}
