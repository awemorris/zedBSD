/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text encodings of the WHATWG Encoding Standard.
 *
 * A label is found by a binary search of the standard's list (the generated
 * base/encoding-table.c).  The decoders are the standard's, one byte at a
 * time: each keeps its state in a struct wb_decoder, and the step that
 * reads a byte gives the code points it completes.  Where the standard
 * says to "prepend" a byte to the stream, the byte is read again by the
 * same step, in the new state.
 */

#include "base/base.h"
#include "base/encoding.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The most units a label may have after its white space is dropped. */
#define ENCODING_LABEL_MAX	64U

/* The code point a sequence that is an error is replaced by. */
#define ENCODING_REPLACEMENT_CHARACTER	0xFFFDU

/* The most bytes of an XML declaration that are read. */
#define ENCODING_XML_SNIFF_MAX	1024U

/* The first and the last pointer of the JIS X 0208 index that Shift_JIS maps to the private use area. */
#define ENCODING_SJIS_PRIVATE_FIRST	8836L
#define ENCODING_SJIS_PRIVATE_LAST	10715L

/* The first and the last pointer of the JIS X 0208 index that Shift_JIS and ISO-2022-JP encode nothing to (the decoder reads them as the user-defined area). */
#define ENCODING_SJIS_EXCLUDED_FIRST	8272L
#define ENCODING_SJIS_EXCLUDED_LAST	8835L

/* The first pointer of the Big5 index that is encoded to: the pointers before it are the lead bytes below 0xA1. */
#define ENCODING_BIG5_FIRST	5024U

/*
 * The character sets the ISO-2022-JP encoder has selected.
 *
 * The encoder writes an escape sequence whenever a character is of a set
 * other than the selected one.
 */
enum encoding_encode_set {
	ENCODE_SET_ASCII = 0,	/* ASCII, where it starts and ends */
	ENCODE_SET_ROMAN,	/* JIS X 0201 Roman, which has the yen sign and the overline */
	ENCODE_SET_JIS0208	/* JIS X 0208, the pairs of bytes */
};

/*
 * The full-width code point ISO-2022-JP writes for each half-width katakana
 * (U+FF61 to U+FF9F), which the encoding has no byte for.
 *
 * Values referenced: WHATWG Encoding Standard (living standard, pinned by
 * tools/regenerate.sh), index iso-2022-jp-katakana: the 63 full-width
 * code points for U+FF61 to U+FF9F (U+FF9E and U+FF9F are the voiced and
 * semi-voiced sound marks U+309B and U+309C).
 */
static const uint16_t encoding_iso2022_katakana[63] = {
	0x3002, 0x300C, 0x300D, 0x3001, 0x30FB, 0x30F2, 0x30A1, 0x30A3, 0x30A5, 0x30A7, 0x30A9, 0x30E3, 0x30E5,
	0x30E7, 0x30C3, 0x30FC, 0x30A2, 0x30A4, 0x30A6, 0x30A8, 0x30AA, 0x30AB, 0x30AD, 0x30AF, 0x30B1, 0x30B3,
	0x30B5, 0x30B7, 0x30B9, 0x30BB, 0x30BD, 0x30BF, 0x30C1, 0x30C4, 0x30C6, 0x30C8, 0x30CA, 0x30CB, 0x30CC,
	0x30CD, 0x30CE, 0x30CF, 0x30D2, 0x30D5, 0x30D8, 0x30DB, 0x30DE, 0x30DF, 0x30E0, 0x30E1, 0x30E2, 0x30E4,
	0x30E6, 0x30E8, 0x30E9, 0x30EA, 0x30EB, 0x30EC, 0x30ED, 0x30EF, 0x30F3, 0x309B, 0x309C
};

/*
 * The private use code points that gb18030 writes as a pair of bytes the
 * index reads as another character, which is how GB18030-2005 text still
 * round-trips: the 18 characters the 2022 edition moved.
 *
 * Values referenced: WHATWG Encoding Standard (living standard, pinned by
 * tools/regenerate.sh), index gb18030: the note on the code points U+E78D
 * to U+E796, U+E81E, U+E826, U+E82B, U+E82C, U+E832, U+E843, U+E854 and
 * U+E864, which the gb18030 encoder maps through a side table to the pairs
 * A6D9 to A6DF, A6EC, A6ED, A6F3, FE59, FE61, FE66, FE67, FE6D, FE7E, FE90
 * and FEA0.
 */
static const struct {
	uint16_t code_point;
	uint16_t bytes;
} encoding_gb18030_side[18] = {
	{ 0xE78D, 0xA6D9 }, { 0xE78E, 0xA6DA }, { 0xE78F, 0xA6DB }, { 0xE790, 0xA6DC },
	{ 0xE791, 0xA6DD }, { 0xE792, 0xA6DE }, { 0xE793, 0xA6DF }, { 0xE794, 0xA6EC },
	{ 0xE795, 0xA6ED }, { 0xE796, 0xA6F3 }, { 0xE81E, 0xFE59 }, { 0xE826, 0xFE61 },
	{ 0xE82B, 0xFE66 }, { 0xE82C, 0xFE67 }, { 0xE832, 0xFE6D }, { 0xE843, 0xFE7E },
	{ 0xE854, 0xFE90 }, { 0xE864, 0xFEA0 }
};

/*
 * The states of the ISO-2022-JP decoder.
 *
 * The first four are the character sets an escape sequence selects; the
 * rest read the bytes of a double-byte character and of an escape sequence.
 */
enum encoding_iso2022_state {
	ISO2022_ASCII = 0,	/* ASCII */
	ISO2022_ROMAN,		/* JIS X 0201 Roman */
	ISO2022_KATAKANA,	/* JIS X 0201 Katakana */
	ISO2022_LEAD,		/* the first byte of a JIS X 0208 character */
	ISO2022_TRAIL,		/* the second byte of one */
	ISO2022_ESCAPE_START,	/* after ESC */
	ISO2022_ESCAPE		/* after ESC and one more byte */
};

static int encoding_is_label_space(unsigned unit);
static int encoding_is_xml_space(unsigned char byte);
static int encoding_is_http_space(unsigned char byte);
static int encoding_search(const char *label);
static int encoding_emit(struct wb_units *out, uint32_t code_point);
static int encoding_emit_error(struct wb_decoder *decoder, struct wb_units *out);
static int encoding_step(struct wb_decoder *decoder, int byte, struct wb_units *out);
static int encoding_step_single_byte(struct wb_decoder *decoder, int byte, struct wb_units *out);
static int encoding_step_user_defined(int byte, struct wb_units *out);
static int encoding_step_replacement(struct wb_decoder *decoder, int byte, struct wb_units *out);
static int encoding_step_utf16(struct wb_decoder *decoder, int byte, struct wb_units *out);
static int encoding_step_shift_jis(struct wb_decoder *decoder, int byte, struct wb_units *out);
static int encoding_step_euc_jp(struct wb_decoder *decoder, int byte, struct wb_units *out);
static int encoding_step_iso2022(struct wb_decoder *decoder, int byte, struct wb_units *out);
static int encoding_iso2022_escape(struct wb_decoder *decoder, int byte, struct wb_units *out);
static int encoding_step_gb18030(struct wb_decoder *decoder, int byte, struct wb_units *out);
static uint32_t encoding_gb18030_ranges(long pointer);
static int encoding_step_big5(struct wb_decoder *decoder, int byte, struct wb_units *out);
static int encoding_step_euc_kr(struct wb_decoder *decoder, int byte, struct wb_units *out);
static long encoding_index_find(const uint16_t *index, size_t count, uint32_t code_point, long skip_first, long skip_last);
static int encoding_encode_point(int encoding, uint32_t code_point, struct wb_buffer *out, int *mapped);
static int encoding_encode_single_byte(int encoding, uint32_t code_point, struct wb_buffer *out, int *mapped);
static int encoding_encode_user_defined(uint32_t code_point, struct wb_buffer *out, int *mapped);
static int encoding_encode_shift_jis(uint32_t code_point, struct wb_buffer *out, int *mapped);
static int encoding_encode_euc_jp(uint32_t code_point, struct wb_buffer *out, int *mapped);
static int encoding_encode_iso2022(int *set, uint32_t *code_point, struct wb_buffer *out, int *mapped);
static int encoding_encode_euc_kr(uint32_t code_point, struct wb_buffer *out, int *mapped);
static int encoding_encode_gb18030(uint32_t code_point, int gbk, struct wb_buffer *out, int *mapped);
static uint32_t encoding_big5_point(size_t pointer);
static int encoding_encode_big5(uint32_t code_point, struct wb_buffer *out, int *mapped);

/*
 * Returns the encoding a label names, or WB_ENCODING_NONE.
 *
 * The label is read as the standard's "get an encoding" does: ASCII white
 * space around it is dropped and the rest is matched without regard to the
 * case of ASCII letters.
 */
int
wb_encoding_from_label(
	const uint16_t *label,
	size_t length)
{
	char text[ENCODING_LABEL_MAX + 1U];
	size_t start;
	size_t end;
	size_t index;
	unsigned unit;

	/* Drops the white space at the start and at the end. */
	start = 0;
	end = length;
	while (start < end && encoding_is_label_space(label[start]))
		start++;
	while (end > start && encoding_is_label_space(label[end - 1U]))
		end--;

	/* Refuses a label that is too long to be any of them. */
	if (end - start > ENCODING_LABEL_MAX)
		return WB_ENCODING_NONE;

	/* Copies the label in lower case, refusing a unit that is NUL or not ASCII. */
	for (index = start; index < end; index++) {
		unit = label[index];
		if (unit == 0U || unit >= 0x80U)
			return WB_ENCODING_NONE;
		if (unit >= (unsigned)'A' && unit <= (unsigned)'Z')
			unit = unit - (unsigned)'A' + (unsigned)'a';
		text[index - start] = (char)unit;
	}
	text[end - start] = '\0';

	/* The encoding the standard's list gives it. */
	return encoding_search(text);
}

/*
 * Returns the encoding a label held as bytes names, or WB_ENCODING_NONE.
 *
 * It reads the label as wb_encoding_from_label does.
 */
int
wb_encoding_from_ascii(
	const unsigned char *label,
	size_t length)
{
	char text[ENCODING_LABEL_MAX + 1U];
	size_t start;
	size_t end;
	size_t index;
	unsigned unit;

	/* Drops the white space at the start and at the end. */
	start = 0;
	end = length;
	while (start < end && encoding_is_label_space(label[start]))
		start++;
	while (end > start && encoding_is_label_space(label[end - 1U]))
		end--;

	/* Refuses a label that is too long to be any of them. */
	if (end - start > ENCODING_LABEL_MAX)
		return WB_ENCODING_NONE;

	/* Copies the label in lower case, refusing a byte that is NUL or not ASCII. */
	for (index = start; index < end; index++) {
		unit = label[index];
		if (unit == 0U || unit >= 0x80U)
			return WB_ENCODING_NONE;
		if (unit >= (unsigned)'A' && unit <= (unsigned)'Z')
			unit = unit - (unsigned)'A' + (unsigned)'a';
		text[index - start] = (char)unit;
	}
	text[end - start] = '\0';

	/* The encoding the standard's list gives it. */
	return encoding_search(text);
}

/*
 * Returns the standard's name of an encoding.
 *
 * A value that is not an encoding is UTF-8, the encoding a zeroed value is.
 */
const char *
wb_encoding_name(
	int encoding)
{
	/* Names UTF-8 for anything out of range. */
	if (encoding < 0 || encoding >= WB_ENCODING_COUNT)
		return wb_encoding_names[WB_ENCODING_UTF_8];

	/* The name of the encoding. */
	return wb_encoding_names[encoding];
}

/*
 * Tells whether the library has a decoder for an encoding.
 *
 * Every encoding of the standard has one.
 */
int
wb_encoding_decodes(
	int encoding)
{
	/* Every encoding of the standard has a decoder here. */
	return encoding >= 0 && encoding < WB_ENCODING_COUNT;
}

/*
 * Reads a byte order mark at the start of bytes.
 *
 * The three marks of the standard's "BOM sniff".
 */
int
wb_encoding_bom(
	const unsigned char *bytes,
	size_t length,
	size_t *skip)
{
	/* No mark until one is found. */
	*skip = 0;

	/* The UTF-8 mark. */
	if (length >= 3U && bytes[0] == 0xEFU && bytes[1] == 0xBBU && bytes[2] == 0xBFU) {
		*skip = 3U;
		return WB_ENCODING_UTF_8;
	}

	/* The UTF-16 marks, big endian then little endian. */
	if (length >= 2U && bytes[0] == 0xFEU && bytes[1] == 0xFFU) {
		*skip = 2U;
		return WB_ENCODING_UTF_16BE;
	}
	if (length >= 2U && bytes[0] == 0xFFU && bytes[1] == 0xFEU) {
		*skip = 2U;
		return WB_ENCODING_UTF_16LE;
	}

	/* None. */
	return WB_ENCODING_NONE;
}

/*
 * Reads the encoding an XML declaration names.
 *
 * The declaration is `<?xml` and a space at the very start, up to `?>`;
 * its encoding is the value after `encoding=`, in quotes, that follows a
 * space.
 */
int
wb_encoding_xml_declared(
	const unsigned char *bytes,
	size_t length)
{
	size_t limit;
	size_t end;
	size_t index;
	size_t value_start;
	int encoding;
	unsigned char quote;

	/* Reads only the start of the bytes, and only an XML declaration. */
	limit = length < ENCODING_XML_SNIFF_MAX ? length : ENCODING_XML_SNIFF_MAX;
	if (limit < 6U)
		return WB_ENCODING_NONE;
	if (memcmp(bytes, "<?xml", 5U) != 0)
		return WB_ENCODING_NONE;
	if (!encoding_is_xml_space(bytes[5]))
		return WB_ENCODING_NONE;

	/* Finds the end of the declaration; one that does not end in the bytes read declares nothing. */
	end = limit;
	for (index = 5U; index + 1U < limit; index++) {
		if (bytes[index] == (unsigned char)'?' && bytes[index + 1U] == (unsigned char)'>') {
			end = index;
			break;
		}
	}
	if (end == limit)
		return WB_ENCODING_NONE;

	/* Finds `encoding` after a space. */
	for (index = 6U; index + 8U <= end; index++) {
		if (!encoding_is_xml_space(bytes[index - 1U]))
			continue;
		if (memcmp(bytes + index, "encoding", 8U) == 0)
			break;
	}
	if (index + 8U > end)
		return WB_ENCODING_NONE;

	/* Reads the equals sign between spaces, and the quote the value starts with. */
	index += 8U;
	while (index < end && encoding_is_xml_space(bytes[index]))
		index++;
	if (index >= end || bytes[index] != (unsigned char)'=')
		return WB_ENCODING_NONE;
	index++;
	while (index < end && encoding_is_xml_space(bytes[index]))
		index++;
	if (index >= end)
		return WB_ENCODING_NONE;
	quote = bytes[index];
	if (quote != (unsigned char)'"' && quote != (unsigned char)'\'')
		return WB_ENCODING_NONE;
	index++;

	/* Reads the value up to the closing quote. */
	value_start = index;
	while (index < end && bytes[index] != quote)
		index++;
	if (index >= end)
		return WB_ENCODING_NONE;

	/* The encoding it names; the bytes are not UTF-16, whatever the declaration says. */
	encoding = wb_encoding_from_ascii(bytes + value_start, index - value_start);
	if (encoding == WB_ENCODING_UTF_16BE || encoding == WB_ENCODING_UTF_16LE)
		return WB_ENCODING_UTF_8;
	return encoding;
}

/*
 * Reads the encoding the first charset parameter of a Content-Type names.
 *
 * The parameters are read from the left after each semicolon: a name, an
 * equals sign and a value that is a token up to the next semicolon or a
 * quoted string (where a backslash makes the next byte itself).  This is
 * the charset of the MIME Sniffing Standard's "parse a MIME type" as the
 * HTML Standard's "determining the character encoding" takes it.
 */
int
wb_encoding_from_content_type(
	const char *type,
	size_t length)
{
	const unsigned char *bytes;
	char value[ENCODING_LABEL_MAX + 1U];
	size_t position;
	size_t name_start;
	size_t name_end;
	size_t value_length;
	size_t index;
	unsigned char letter;
	int is_charset;
	int quoted;

	/* Nothing is declared by a missing or empty header. */
	if (type == NULL || length == 0U)
		return WB_ENCODING_NONE;
	bytes = (const unsigned char *)type;

	/* Skips the essence: the parameters start after its first semicolon. */
	position = 0;
	while (position < length && bytes[position] != (unsigned char)';')
		position++;

	/* Reads each parameter. */
	while (position < length) {
		/* Past the semicolon and the white space before the name. */
		position++;
		while (position < length && encoding_is_http_space(bytes[position]))
			position++;

		/* The name runs to an equals sign or the next semicolon. */
		name_start = position;
		while (position < length && bytes[position] != (unsigned char)'=' && bytes[position] != (unsigned char)';')
			position++;
		name_end = position;
		while (name_end > name_start && encoding_is_http_space(bytes[name_end - 1U]))
			name_end--;

		/* A parameter with no value is skipped. */
		if (position >= length || bytes[position] == (unsigned char)';')
			continue;
		position++;

		/* Whether this is the charset, without regard to the case of ASCII letters. */
		is_charset = 0;
		if (name_end - name_start == 7U) {
			is_charset = 1;
			for (index = 0; index < 7U; index++) {
				letter = bytes[name_start + index];
				if (letter >= (unsigned char)'A' && letter <= (unsigned char)'Z')
					letter = (unsigned char)(letter - (unsigned char)'A' + (unsigned char)'a');
				if (letter != (unsigned char)"charset"[index])
					is_charset = 0;
			}
		}

		/* A quoted value runs to the closing quote, a backslash escaping the next byte. */
		value_length = 0;
		quoted = position < length && bytes[position] == (unsigned char)'"';
		if (quoted) {
			position++;
			while (position < length && bytes[position] != (unsigned char)'"') {
				if (bytes[position] == (unsigned char)'\\' && position + 1U < length)
					position++;
				if (is_charset && value_length < ENCODING_LABEL_MAX)
					value[value_length++] = (char)bytes[position];
				else if (is_charset)
					value_length = ENCODING_LABEL_MAX + 1U;
				position++;
			}
			if (position < length)
				position++;
			while (position < length && bytes[position] != (unsigned char)';')
				position++;
		} else {
			/* An unquoted value runs to the next semicolon. */
			while (position < length && bytes[position] != (unsigned char)';') {
				if (is_charset && value_length < ENCODING_LABEL_MAX)
					value[value_length++] = (char)bytes[position];
				else if (is_charset)
					value_length = ENCODING_LABEL_MAX + 1U;
				position++;
			}
		}

		/* Only the first charset counts; a label that is too long names nothing. */
		if (is_charset) {
			if (value_length > ENCODING_LABEL_MAX)
				return WB_ENCODING_NONE;
			return wb_encoding_from_ascii((const unsigned char *)value, value_length);
		}
	}

	/* No charset parameter. */
	return WB_ENCODING_NONE;
}

/*
 * Prepares a decoder for the encoding at the start of a stream.
 *
 * Every field is zero but the ISO-2022-JP state, which starts in ASCII,
 * and that is zero too.
 */
void
wb_decoder_init(
	struct wb_decoder *decoder,
	int encoding)
{
	/* Clears the state and names the encoding. */
	memset(decoder, 0, sizeof(*decoder));
	decoder->encoding = encoding;
	decoder->state = ISO2022_ASCII;
	decoder->output_state = ISO2022_ASCII;
}

/*
 * Decodes bytes of the stream and appends the text to out.
 *
 * Each byte is one step; the end of the stream is one more, with no byte.
 */
int
wb_decoder_feed(
	struct wb_decoder *decoder,
	const unsigned char *bytes,
	size_t length,
	int last,
	struct wb_units *out)
{
	size_t index;
	int error;

	/* UTF-8 and a value that is not an encoding are not read here. */
	if (decoder->encoding == WB_ENCODING_UTF_8 || !wb_encoding_decodes(decoder->encoding))
		return EINVAL;

	/* Reads each byte. */
	for (index = 0; index < length; index++) {
		error = encoding_step(decoder, (int)bytes[index], out);
		if (error != 0)
			return error;
	}

	/* Reads the end of the stream. */
	if (last) {
		error = encoding_step(decoder, -1, out);
		if (error != 0)
			return error;
	}

	/* Succeeded: the text is at the end of out. */
	return 0;
}

/*
 * Decodes bytes as the Encoding Standard's "decode" does.
 *
 * The mark is sniffed first and wins over the encoding asked for; UTF-8 is
 * read by the UTF-8 reader of the base library, every other encoding by a
 * decoder.
 */
int
wb_encoding_decode(
	int encoding,
	const unsigned char *bytes,
	size_t length,
	struct wb_units *out,
	int *used)
{
	struct wb_decoder decoder;
	size_t skip;
	int marked;
	int error;

	/* Lets a byte order mark choose the encoding and drops it from the text. */
	marked = wb_encoding_bom(bytes, length, &skip);
	if (marked != WB_ENCODING_NONE) {
		encoding = marked;
		bytes += skip;
		length -= skip;
	}

	/* A value that is not an encoding is read as UTF-8. */
	if (!wb_encoding_decodes(encoding))
		encoding = WB_ENCODING_UTF_8;
	*used = encoding;

	/* UTF-8 has its own reader. */
	if (encoding == WB_ENCODING_UTF_8) {
		error = wb_utf8_to_units(bytes, length, out);
		if (error != 0)
			return error;
		return 0;
	}

	/* The others are read by their decoder, the whole input at once. */
	wb_decoder_init(&decoder, encoding);
	error = wb_decoder_feed(&decoder, bytes, length, 1, out);
	if (error != 0)
		return error;

	/* Succeeded: the text is at the end of out. */
	return 0;
}

/*
 * Returns the encoding the Encoding Standard's "get an output encoding"
 * gives for an encoding.
 *
 * The decoders of replacement and of UTF-16 have no encoder; text goes out
 * as UTF-8 for them, and for a value that is not an encoding.
 */
int
wb_encoding_output(
	int encoding)
{
	/* No encoder of their own. */
	if (encoding == WB_ENCODING_REPLACEMENT || encoding == WB_ENCODING_UTF_16BE || encoding == WB_ENCODING_UTF_16LE)
		return WB_ENCODING_UTF_8;

	/* A value that is not an encoding. */
	if (!wb_encoding_decodes(encoding))
		return WB_ENCODING_UTF_8;

	/* The others encode as they decode. */
	return encoding;
}

/*
 * Encodes text in an encoding, as the Encoding Standard's encoders do with
 * the "html" error mode (the encoders are those of the standard's "get an
 * encoder" for each encoding).
 *
 * A character the encoding cannot hold is written as the decimal character
 * reference "&#N;".  A lone surrogate is U+FFFD first.
 */
int
wb_encoding_encode(
	int encoding,
	const uint16_t *units,
	size_t length,
	struct wb_buffer *out)
{
	uint32_t code_point;
	size_t position;
	size_t used;
	int set;
	int mapped;
	int error;

	/* The encoding that encodes for this one. */
	encoding = wb_encoding_output(encoding);

	/* UTF-8 holds every character. */
	if (encoding == WB_ENCODING_UTF_8)
		return wb_units_to_utf8(units, length, out);

	/* Each character in turn; ISO-2022-JP keeps the character set the last one left it in. */
	set = ENCODE_SET_ASCII;
	position = 0;
	while (position < length) {
		used = wb_utf16_decode(units + position, length - position, &code_point);
		position += used;
		if (code_point >= 0xD800U && code_point <= 0xDFFFU)
			code_point = ENCODING_REPLACEMENT_CHARACTER;

		/* One character, in the encoding's bytes. */
		mapped = 1;
		if (encoding == WB_ENCODING_ISO_2022_JP) {
			error = encoding_encode_iso2022(&set, &code_point, out, &mapped);
		} else {
			error = encoding_encode_point(encoding, code_point, out, &mapped);
		}
		if (error != 0)
			return error;

		/* A character the encoding cannot hold is written as a character reference. */
		if (!mapped) {
			error = wb_buffer_printf(out, "&#%lu;", (unsigned long)code_point);
			if (error != 0)
				return error;
		}
	}

	/* ISO-2022-JP ends in ASCII. */
	if (set != ENCODE_SET_ASCII)
		return wb_buffer_append_string(out, "\033(B");

	/* Succeeded: the bytes are at the end of out. */
	return 0;
}

/*
 * Encodes one name or value as the application/x-www-form-urlencoded
 * serializer does.
 *
 * The text goes through wb_encoding_encode; of the bytes, letters, digits
 * and *-._ stay, a space is "+", and the others are "%" and two upper-case
 * hexadecimal digits.
 */
int
wb_encoding_form_urlencode(
	int encoding,
	const uint16_t *units,
	size_t length,
	struct wb_buffer *out)
{
	static const char hex[] = "0123456789ABCDEF";
	struct wb_buffer bytes;
	size_t index;
	unsigned char byte;
	int kept;
	int error;

	/* The text in the encoding's bytes. */
	wb_buffer_init(&bytes);
	error = wb_encoding_encode(encoding, units, length, &bytes);

	/* Each byte, kept, as a plus sign, or percent-encoded. */
	for (index = 0; index < bytes.length && error == 0; index++) {
		byte = bytes.data[index];
		kept = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9')
		    || byte == '*' || byte == '-' || byte == '.' || byte == '_';
		if (kept) {
			error = wb_buffer_append_byte(out, byte);
		} else if (byte == ' ') {
			error = wb_buffer_append_byte(out, '+');
		} else {
			error = wb_buffer_append_byte(out, '%');
			if (error == 0)
				error = wb_buffer_append_byte(out, (unsigned char)hex[byte >> 4]);
			if (error == 0)
				error = wb_buffer_append_byte(out, (unsigned char)hex[byte & 0x0FU]);
		}
	}
	wb_buffer_release(&bytes);
	if (error != 0)
		return error;

	/* Succeeded: the serialized text is at the end of out. */
	return 0;
}

/* Tells whether a unit is the ASCII white space that is dropped around a label. */
static int
encoding_is_label_space(
	unsigned unit)
{
	/* Tab, line feed, form feed, carriage return and space. */
	return unit == 0x09U || unit == 0x0AU || unit == 0x0CU || unit == 0x0DU || unit == 0x20U;
}

/* Tells whether a byte is the white space of an XML declaration. */
static int
encoding_is_xml_space(
	unsigned char byte)
{
	/* Space, tab, line feed and carriage return. */
	return byte == 0x20U || byte == 0x09U || byte == 0x0AU || byte == 0x0DU;
}

/* Tells whether a byte is the white space of an HTTP header value. */
static int
encoding_is_http_space(
	unsigned char byte)
{
	/* Tab, line feed, carriage return and space. */
	return byte == 0x09U || byte == 0x0AU || byte == 0x0DU || byte == 0x20U;
}

/* Finds a label, already in lower case, in the sorted list and returns its encoding, or WB_ENCODING_NONE. */
static int
encoding_search(
	const char *label)
{
	size_t low;
	size_t high;
	size_t middle;
	int order;

	/* Halves the range until the label is found or none is left. */
	low = 0;
	high = wb_encoding_label_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		order = strcmp(label, wb_encoding_labels[middle].label);
		if (order == 0)
			return wb_encoding_labels[middle].encoding;
		if (order < 0)
			high = middle;
		else
			low = middle + 1U;
	}

	/* No such label. */
	return WB_ENCODING_NONE;
}

/* Appends a code point to the text. */
static int
encoding_emit(
	struct wb_units *out,
	uint32_t code_point)
{
	return wb_units_append_code_point(out, code_point);
}

/* Counts a sequence that is an error and appends the character that stands for it. */
static int
encoding_emit_error(
	struct wb_decoder *decoder,
	struct wb_units *out)
{
	decoder->errors++;
	return wb_units_append_code_point(out, ENCODING_REPLACEMENT_CHARACTER);
}

/* Reads one byte (or, with -1, the end of the stream) in the decoder's encoding. */
static int
encoding_step(
	struct wb_decoder *decoder,
	int byte,
	struct wb_units *out)
{
	/* The single-byte encodings share one step. */
	if (decoder->encoding >= WB_ENCODING_SINGLE_BYTE_FIRST
	    && decoder->encoding < WB_ENCODING_SINGLE_BYTE_FIRST + WB_ENCODING_SINGLE_BYTE_COUNT)
		return encoding_step_single_byte(decoder, byte, out);

	/* The others each have a step of their own. */
	switch (decoder->encoding) {
	case WB_ENCODING_X_USER_DEFINED:
		return encoding_step_user_defined(byte, out);
	case WB_ENCODING_REPLACEMENT:
		return encoding_step_replacement(decoder, byte, out);
	case WB_ENCODING_UTF_16BE:
	case WB_ENCODING_UTF_16LE:
		return encoding_step_utf16(decoder, byte, out);
	case WB_ENCODING_SHIFT_JIS:
		return encoding_step_shift_jis(decoder, byte, out);
	case WB_ENCODING_EUC_JP:
		return encoding_step_euc_jp(decoder, byte, out);
	case WB_ENCODING_ISO_2022_JP:
		return encoding_step_iso2022(decoder, byte, out);
	case WB_ENCODING_GBK:
	case WB_ENCODING_GB18030:
		return encoding_step_gb18030(decoder, byte, out);
	case WB_ENCODING_BIG5:
		return encoding_step_big5(decoder, byte, out);
	case WB_ENCODING_EUC_KR:
		return encoding_step_euc_kr(decoder, byte, out);
	default:
		break;
	}

	/* A value that is not an encoding reads nothing; wb_decoder_feed refuses one, so none comes here. */
	return 0;
}

/* Reads one byte of a single-byte encoding: ASCII is itself, the rest is the encoding's table. */
static int
encoding_step_single_byte(
	struct wb_decoder *decoder,
	int byte,
	struct wb_units *out)
{
	unsigned code_point;

	/* The end of the stream has nothing pending. */
	if (byte < 0)
		return 0;

	/* ASCII is the same in all of them. */
	if (byte < 0x80)
		return encoding_emit(out, (uint32_t)byte);

	/* The table's code point, or an error for a byte that has none. */
	code_point = wb_encoding_single_byte[decoder->encoding - WB_ENCODING_SINGLE_BYTE_FIRST][byte - 0x80];
	if (code_point == 0U)
		return encoding_emit_error(decoder, out);
	return encoding_emit(out, code_point);
}

/* Reads one byte of x-user-defined: ASCII is itself, the rest is in the private use area. */
static int
encoding_step_user_defined(
	int byte,
	struct wb_units *out)
{
	/* The end of the stream has nothing pending. */
	if (byte < 0)
		return 0;

	/* ASCII is itself. */
	if (byte < 0x80)
		return encoding_emit(out, (uint32_t)byte);

	/* The other bytes are U+F780 to U+F7FF. */
	return encoding_emit(out, 0xF780U + (uint32_t)(byte - 0x80));
}

/* Reads one byte of the replacement encoding: a stream that has any byte is one error. */
static int
encoding_step_replacement(
	struct wb_decoder *decoder,
	int byte,
	struct wb_units *out)
{
	/* The end of the stream has nothing pending. */
	if (byte < 0)
		return 0;

	/* The first byte is the one error; the rest is dropped. */
	if (decoder->replaced)
		return 0;
	decoder->replaced = 1;
	return encoding_emit_error(decoder, out);
}

/* Reads one byte of UTF-16, big or little endian: two bytes make a unit, a pair of units a character. */
static int
encoding_step_utf16(
	struct wb_decoder *decoder,
	int byte,
	struct wb_units *out)
{
	unsigned unit;
	unsigned high;
	int error;

	/* The end of the stream: a half unit or a high surrogate with no low one is one error. */
	if (byte < 0) {
		if (decoder->have_lead || decoder->lead_surrogate != 0U) {
			decoder->have_lead = 0;
			decoder->lead = 0;
			decoder->lead_surrogate = 0;
			return encoding_emit_error(decoder, out);
		}
		return 0;
	}

	/* The first byte of a unit waits for the second. */
	if (!decoder->have_lead) {
		decoder->lead = (unsigned)byte;
		decoder->have_lead = 1;
		return 0;
	}

	/* The two bytes make a unit. */
	if (decoder->encoding == WB_ENCODING_UTF_16BE)
		unit = (decoder->lead << 8) | (unsigned)byte;
	else
		unit = ((unsigned)byte << 8) | decoder->lead;
	decoder->have_lead = 0;
	decoder->lead = 0;

	/* A high surrogate before it takes this unit as its low surrogate; if it is not one, it is an error and this unit starts over. */
	if (decoder->lead_surrogate != 0U) {
		high = decoder->lead_surrogate;
		decoder->lead_surrogate = 0;
		if (unit >= 0xDC00U && unit <= 0xDFFFU)
			return encoding_emit(out, 0x10000U + ((high - 0xD800U) << 10) + (unit - 0xDC00U));
		error = encoding_emit_error(decoder, out);
		if (error != 0)
			return error;
	}

	/* A high surrogate waits for its low one; a low one alone is an error; any other unit is a character. */
	if (unit >= 0xD800U && unit <= 0xDBFFU) {
		decoder->lead_surrogate = unit;
		return 0;
	}
	if (unit >= 0xDC00U && unit <= 0xDFFFU)
		return encoding_emit_error(decoder, out);
	return encoding_emit(out, unit);
}

/* Reads one byte of Shift_JIS: single bytes, the half-width katakana and pairs of the JIS X 0208 index. */
static int
encoding_step_shift_jis(
	struct wb_decoder *decoder,
	int byte,
	struct wb_units *out)
{
	long pointer;
	unsigned lead;
	unsigned offset;
	unsigned lead_offset;
	int error;

	/* The end of the stream: a lead byte with no second byte is one error. */
	if (byte < 0) {
		if (decoder->lead != 0U) {
			decoder->lead = 0;
			return encoding_emit_error(decoder, out);
		}
		return 0;
	}

	/* The second byte of a pair. */
	if (decoder->lead != 0U) {
		lead = decoder->lead;
		decoder->lead = 0;
		pointer = -1L;
		offset = byte < 0x7F ? 0x40U : 0x41U;
		lead_offset = lead < 0xA0U ? 0x81U : 0xC1U;

		/* A second byte in the ranges of one makes a pointer into the index. */
		if ((byte >= 0x40 && byte <= 0x7E) || (byte >= 0x80 && byte <= 0xFC))
			pointer = (long)(lead - lead_offset) * 188L + (long)byte - (long)offset;

		/* The pointers of the user-defined area are private use characters. */
		if (pointer >= ENCODING_SJIS_PRIVATE_FIRST && pointer <= ENCODING_SJIS_PRIVATE_LAST)
			return encoding_emit(out, (uint32_t)(0xE000L - ENCODING_SJIS_PRIVATE_FIRST + pointer));

		/* The others are the index's code point, if it has one. */
		if (pointer >= 0L && (size_t)pointer < wb_encoding_jis0208_count && wb_encoding_jis0208[pointer] != 0U)
			return encoding_emit(out, wb_encoding_jis0208[pointer]);

		/* An error; a second byte that is ASCII is then read again as a byte of its own. */
		error = encoding_emit_error(decoder, out);
		if (error != 0)
			return error;
		if (byte < 0x80)
			return encoding_step_shift_jis(decoder, byte, out);
		return 0;
	}

	/* ASCII, and 0x80, are themselves. */
	if (byte <= 0x80)
		return encoding_emit(out, (uint32_t)byte);

	/* The half-width katakana. */
	if (byte >= 0xA1 && byte <= 0xDF)
		return encoding_emit(out, 0xFF61U - 0xA1U + (uint32_t)byte);

	/* A lead byte waits for its second byte. */
	if ((byte >= 0x81 && byte <= 0x9F) || (byte >= 0xE0 && byte <= 0xFC)) {
		decoder->lead = (unsigned)byte;
		return 0;
	}

	/* Any other byte is an error. */
	return encoding_emit_error(decoder, out);
}

/* Reads one byte of EUC-JP: single bytes, the half-width katakana and pairs of the JIS X 0208 or 0212 index. */
static int
encoding_step_euc_jp(
	struct wb_decoder *decoder,
	int byte,
	struct wb_units *out)
{
	long pointer;
	unsigned lead;
	unsigned code_point;
	int use_jis0212;
	int error;

	/* The end of the stream: a lead byte with no second byte is one error. */
	if (byte < 0) {
		if (decoder->lead != 0U) {
			decoder->lead = 0;
			return encoding_emit_error(decoder, out);
		}
		return 0;
	}

	/* The half-width katakana after 0x8E. */
	if (decoder->lead == 0x8EU && byte >= 0xA1 && byte <= 0xDF) {
		decoder->lead = 0;
		return encoding_emit(out, 0xFF61U - 0xA1U + (uint32_t)byte);
	}

	/* The first byte of a pair of the other index, after 0x8F. */
	if (decoder->lead == 0x8FU && byte >= 0xA1 && byte <= 0xFE) {
		decoder->jis0212 = 1;
		decoder->lead = (unsigned)byte;
		return 0;
	}

	/* The second byte of a pair. */
	if (decoder->lead != 0U) {
		lead = decoder->lead;
		use_jis0212 = decoder->jis0212;
		decoder->lead = 0;
		decoder->jis0212 = 0;
		code_point = 0;

		/* Two bytes in 0xA1 to 0xFE make a pointer into the index the first one chose. */
		if (lead >= 0xA1U && lead <= 0xFEU && byte >= 0xA1 && byte <= 0xFE) {
			pointer = (long)(lead - 0xA1U) * 94L + (long)(byte - 0xA1);
			if (use_jis0212) {
				if ((size_t)pointer < wb_encoding_jis0212_count)
					code_point = wb_encoding_jis0212[pointer];
			} else {
				if ((size_t)pointer < wb_encoding_jis0208_count)
					code_point = wb_encoding_jis0208[pointer];
			}
		}
		if (code_point != 0U)
			return encoding_emit(out, code_point);

		/* An error; a second byte that is ASCII is then read again as a byte of its own. */
		error = encoding_emit_error(decoder, out);
		if (error != 0)
			return error;
		if (byte < 0x80)
			return encoding_step_euc_jp(decoder, byte, out);
		return 0;
	}

	/* ASCII is itself. */
	if (byte < 0x80)
		return encoding_emit(out, (uint32_t)byte);

	/* A lead byte waits for its second byte. */
	if (byte == 0x8E || byte == 0x8F || (byte >= 0xA1 && byte <= 0xFE)) {
		decoder->lead = (unsigned)byte;
		return 0;
	}

	/* Any other byte is an error. */
	return encoding_emit_error(decoder, out);
}

/* Reads one byte of ISO-2022-JP: ASCII, Roman and Katakana singles and JIS X 0208 pairs, switched by escape sequences. */
static int
encoding_step_iso2022(
	struct wb_decoder *decoder,
	int byte,
	struct wb_units *out)
{
	long pointer;
	unsigned code_point;
	int error;

	switch (decoder->state) {
	case ISO2022_ASCII:
		/* ESC starts an escape sequence. */
		if (byte == 0x1B) {
			decoder->state = ISO2022_ESCAPE_START;
			return 0;
		}

		/* The end of the stream has nothing pending. */
		if (byte < 0)
			return 0;

		/* ASCII is itself, but the shift controls, which it takes as errors. */
		decoder->output_flag = 0;
		if (byte <= 0x7F && byte != 0x0E && byte != 0x0F)
			return encoding_emit(out, (uint32_t)byte);
		return encoding_emit_error(decoder, out);

	case ISO2022_ROMAN:
		/* ESC starts an escape sequence. */
		if (byte == 0x1B) {
			decoder->state = ISO2022_ESCAPE_START;
			return 0;
		}

		/* The end of the stream has nothing pending. */
		if (byte < 0)
			return 0;

		/* The yen sign and the overline replace two ASCII characters; the rest is ASCII but the shift controls. */
		decoder->output_flag = 0;
		if (byte == 0x5C)
			return encoding_emit(out, 0x00A5U);
		if (byte == 0x7E)
			return encoding_emit(out, 0x203EU);
		if (byte <= 0x7F && byte != 0x0E && byte != 0x0F)
			return encoding_emit(out, (uint32_t)byte);
		return encoding_emit_error(decoder, out);

	case ISO2022_KATAKANA:
		/* ESC starts an escape sequence. */
		if (byte == 0x1B) {
			decoder->state = ISO2022_ESCAPE_START;
			return 0;
		}

		/* The end of the stream has nothing pending. */
		if (byte < 0)
			return 0;

		/* The half-width katakana are 0x21 to 0x5F. */
		decoder->output_flag = 0;
		if (byte >= 0x21 && byte <= 0x5F)
			return encoding_emit(out, 0xFF61U - 0x21U + (uint32_t)byte);
		return encoding_emit_error(decoder, out);

	case ISO2022_LEAD:
		/* ESC starts an escape sequence. */
		if (byte == 0x1B) {
			decoder->state = ISO2022_ESCAPE_START;
			return 0;
		}

		/* The end of the stream has nothing pending. */
		if (byte < 0)
			return 0;

		/* The first byte of a pair waits for the second. */
		decoder->output_flag = 0;
		if (byte >= 0x21 && byte <= 0x7E) {
			decoder->lead = (unsigned)byte;
			decoder->state = ISO2022_TRAIL;
			return 0;
		}
		return encoding_emit_error(decoder, out);

	case ISO2022_TRAIL:
		/* An escape in the middle of a pair is an error, and starts the sequence. */
		if (byte == 0x1B) {
			decoder->state = ISO2022_ESCAPE_START;
			return encoding_emit_error(decoder, out);
		}

		/* The second byte makes a pointer into the JIS X 0208 index. */
		if (byte >= 0x21 && byte <= 0x7E) {
			decoder->state = ISO2022_LEAD;
			pointer = (long)(decoder->lead - 0x21U) * 94L + (long)(byte - 0x21);
			code_point = 0;
			if ((size_t)pointer < wb_encoding_jis0208_count)
				code_point = wb_encoding_jis0208[pointer];
			if (code_point == 0U)
				return encoding_emit_error(decoder, out);
			return encoding_emit(out, code_point);
		}

		/* The end of the stream, or another byte, is an error; the end is then read again. */
		decoder->state = ISO2022_LEAD;
		error = encoding_emit_error(decoder, out);
		if (error != 0)
			return error;
		if (byte < 0)
			return encoding_step_iso2022(decoder, byte, out);
		return 0;

	case ISO2022_ESCAPE_START:
		/* A sequence goes on with 0x24 or 0x28. */
		if (byte == 0x24 || byte == 0x28) {
			decoder->lead = (unsigned)byte;
			decoder->state = ISO2022_ESCAPE;
			return 0;
		}

		/* Anything else is an error, and is read again in the state before the escape. */
		decoder->output_flag = 0;
		decoder->state = decoder->output_state;
		error = encoding_emit_error(decoder, out);
		if (error != 0)
			return error;
		return encoding_step_iso2022(decoder, byte, out);

	case ISO2022_ESCAPE:
		return encoding_iso2022_escape(decoder, byte, out);

	default:
		break;
	}

	/* No other state exists. */
	return 0;
}

/* Reads the last byte of an ISO-2022-JP escape sequence and switches to the character set it selects. */
static int
encoding_iso2022_escape(
	struct wb_decoder *decoder,
	int byte,
	struct wb_units *out)
{
	unsigned lead;
	int selected;
	int was_output;
	int error;

	/* The sequences that select a character set. */
	lead = decoder->lead;
	decoder->lead = 0;
	selected = -1;
	if (lead == 0x28U && byte == 0x42)
		selected = ISO2022_ASCII;
	else if (lead == 0x28U && byte == 0x4A)
		selected = ISO2022_ROMAN;
	else if (lead == 0x28U && byte == 0x49)
		selected = ISO2022_KATAKANA;
	else if (lead == 0x24U && (byte == 0x40 || byte == 0x42))
		selected = ISO2022_LEAD;

	/* A known sequence switches the set; two in a row with nothing between them is an error. */
	if (selected >= 0) {
		decoder->state = selected;
		decoder->output_state = selected;
		was_output = decoder->output_flag;
		decoder->output_flag = 1;
		if (was_output)
			return encoding_emit_error(decoder, out);
		return 0;
	}

	/* An unknown one is an error; its two bytes are read again in the state before the escape. */
	decoder->output_flag = 0;
	decoder->state = decoder->output_state;
	error = encoding_emit_error(decoder, out);
	if (error != 0)
		return error;
	error = encoding_step_iso2022(decoder, (int)lead, out);
	if (error != 0)
		return error;
	return encoding_step_iso2022(decoder, byte, out);
}

/* Reads one byte of gb18030 (GBK has the same decoder): ASCII, 0x80, two-byte pairs of the index and four-byte sequences of the ranges. */
static int
encoding_step_gb18030(
	struct wb_decoder *decoder,
	int byte,
	struct wb_units *out)
{
	long pointer;
	unsigned first;
	unsigned second;
	unsigned third;
	unsigned offset;
	uint32_t code_point;
	int error;

	/* The end of the stream: an unfinished sequence is one error. */
	if (byte < 0) {
		if (decoder->lead != 0U || decoder->second != 0U || decoder->third != 0U) {
			decoder->lead = 0;
			decoder->second = 0;
			decoder->third = 0;
			return encoding_emit_error(decoder, out);
		}
		return 0;
	}

	/* The fourth byte of a four-byte sequence. */
	if (decoder->third != 0U) {
		first = decoder->lead;
		second = decoder->second;
		third = decoder->third;
		decoder->lead = 0;
		decoder->second = 0;
		decoder->third = 0;

		/* A byte that is not a digit is an error; the second, the third and this byte are read again. */
		if (byte < 0x30 || byte > 0x39) {
			error = encoding_emit_error(decoder, out);
			if (error != 0)
				return error;
			error = encoding_step_gb18030(decoder, (int)second, out);
			if (error != 0)
				return error;
			error = encoding_step_gb18030(decoder, (int)third, out);
			if (error != 0)
				return error;
			return encoding_step_gb18030(decoder, byte, out);
		}

		/* The four bytes make a pointer into the ranges. */
		pointer = (long)(first - 0x81U) * 12600L + (long)(second - 0x30U) * 1260L
		    + (long)(third - 0x81U) * 10L + (long)byte - 0x30L;
		code_point = encoding_gb18030_ranges(pointer);
		if (code_point == 0U)
			return encoding_emit_error(decoder, out);
		return encoding_emit(out, code_point);
	}

	/* The third byte of a four-byte sequence. */
	if (decoder->second != 0U) {
		if (byte >= 0x81 && byte <= 0xFE) {
			decoder->third = (unsigned)byte;
			return 0;
		}

		/* An error; the second and this byte are read again. */
		second = decoder->second;
		decoder->lead = 0;
		decoder->second = 0;
		error = encoding_emit_error(decoder, out);
		if (error != 0)
			return error;
		error = encoding_step_gb18030(decoder, (int)second, out);
		if (error != 0)
			return error;
		return encoding_step_gb18030(decoder, byte, out);
	}

	/* The second byte: a digit starts a four-byte sequence, anything else ends a pair. */
	if (decoder->lead != 0U) {
		if (byte >= 0x30 && byte <= 0x39) {
			decoder->second = (unsigned)byte;
			return 0;
		}
		first = decoder->lead;
		decoder->lead = 0;
		pointer = -1L;
		offset = byte < 0x7F ? 0x40U : 0x41U;
		if ((byte >= 0x40 && byte <= 0x7E) || (byte >= 0x80 && byte <= 0xFE))
			pointer = (long)(first - 0x81U) * 190L + (long)byte - (long)offset;
		if (pointer >= 0L && (size_t)pointer < wb_encoding_gb18030_count && wb_encoding_gb18030[pointer] != 0U)
			return encoding_emit(out, wb_encoding_gb18030[pointer]);

		/* An error; a second byte that is ASCII is then read again as a byte of its own. */
		error = encoding_emit_error(decoder, out);
		if (error != 0)
			return error;
		if (byte < 0x80)
			return encoding_step_gb18030(decoder, byte, out);
		return 0;
	}

	/* ASCII is itself, and 0x80 is the euro sign. */
	if (byte < 0x80)
		return encoding_emit(out, (uint32_t)byte);
	if (byte == 0x80)
		return encoding_emit(out, 0x20ACU);

	/* A first byte waits for the next. */
	if (byte >= 0x81 && byte <= 0xFE) {
		decoder->lead = (unsigned)byte;
		return 0;
	}

	/* 0xFF is an error. */
	return encoding_emit_error(decoder, out);
}

/* Returns the code point of a four-byte pointer of gb18030 (the standard's "index gb18030 ranges code point"), or 0 for none. */
static uint32_t
encoding_gb18030_ranges(
	long pointer)
{
	size_t low;
	size_t high;
	size_t middle;

	/* The pointers that have none. */
	if ((pointer > 39419L && pointer < 189000L) || pointer > 1237575L)
		return 0;

	/* The one exception to the ranges, and the supplementary planes. */
	if (pointer == 7457L)
		return 0xE7C7U;
	if (pointer >= 189000L)
		return 0x10000U + (uint32_t)(pointer - 189000L);

	/* The last range that starts at or before the pointer. */
	low = 0;
	high = wb_encoding_gb18030_ranges_count;
	while (high - low > 1U) {
		middle = low + (high - low) / 2U;
		if ((long)wb_encoding_gb18030_ranges[middle][0] <= pointer)
			low = middle;
		else
			high = middle;
	}
	return wb_encoding_gb18030_ranges[low][1] + (uint32_t)(pointer - (long)wb_encoding_gb18030_ranges[low][0]);
}

/* Reads one byte of Big5: ASCII and pairs of the index, four of which are two code points each. */
static int
encoding_step_big5(
	struct wb_decoder *decoder,
	int byte,
	struct wb_units *out)
{
	long pointer;
	unsigned lead;
	unsigned offset;
	uint32_t code_point;
	uint32_t base_point;
	uint32_t mark;
	int error;

	/* The end of the stream: a lead byte with no second byte is one error. */
	if (byte < 0) {
		if (decoder->lead != 0U) {
			decoder->lead = 0;
			return encoding_emit_error(decoder, out);
		}
		return 0;
	}

	/* The second byte of a pair. */
	if (decoder->lead != 0U) {
		lead = decoder->lead;
		decoder->lead = 0;
		pointer = -1L;
		offset = byte < 0x7F ? 0x40U : 0x62U;
		if ((byte >= 0x40 && byte <= 0x7E) || (byte >= 0xA1 && byte <= 0xFE))
			pointer = (long)(lead - 0x81U) * 157L + (long)byte - (long)offset;

		/* The four pointers that are a letter and a combining mark. */
		base_point = 0;
		mark = 0;
		if (pointer == 1133L || pointer == 1135L)
			base_point = 0x00CAU;
		if (pointer == 1164L || pointer == 1166L)
			base_point = 0x00EAU;
		if (base_point != 0U) {
			mark = pointer == 1133L || pointer == 1164L ? 0x0304U : 0x030CU;
			error = encoding_emit(out, base_point);
			if (error != 0)
				return error;
			return encoding_emit(out, mark);
		}

		/* The index's code point; a flag adds plane 2 to the 16 bits kept. */
		code_point = 0;
		if (pointer >= 0L && (size_t)pointer < wb_encoding_big5_count && wb_encoding_big5[pointer] != 0U) {
			code_point = wb_encoding_big5[pointer];
			if ((wb_encoding_big5_plane2[(size_t)pointer >> 3] >> ((size_t)pointer & 7U)) & 1U)
				code_point += 0x20000U;
		}
		if (code_point != 0U)
			return encoding_emit(out, code_point);

		/* An error; a second byte that is ASCII is then read again as a byte of its own. */
		error = encoding_emit_error(decoder, out);
		if (error != 0)
			return error;
		if (byte < 0x80)
			return encoding_step_big5(decoder, byte, out);
		return 0;
	}

	/* ASCII is itself. */
	if (byte < 0x80)
		return encoding_emit(out, (uint32_t)byte);

	/* A lead byte waits for its second byte. */
	if (byte >= 0x81 && byte <= 0xFE) {
		decoder->lead = (unsigned)byte;
		return 0;
	}

	/* Any other byte is an error. */
	return encoding_emit_error(decoder, out);
}

/* Reads one byte of EUC-KR: ASCII and pairs of the index. */
static int
encoding_step_euc_kr(
	struct wb_decoder *decoder,
	int byte,
	struct wb_units *out)
{
	long pointer;
	unsigned lead;
	int error;

	/* The end of the stream: a lead byte with no second byte is one error. */
	if (byte < 0) {
		if (decoder->lead != 0U) {
			decoder->lead = 0;
			return encoding_emit_error(decoder, out);
		}
		return 0;
	}

	/* The second byte of a pair. */
	if (decoder->lead != 0U) {
		lead = decoder->lead;
		decoder->lead = 0;
		pointer = -1L;
		if (byte >= 0x41 && byte <= 0xFE)
			pointer = (long)(lead - 0x81U) * 190L + (long)(byte - 0x41);
		if (pointer >= 0L && (size_t)pointer < wb_encoding_euc_kr_count && wb_encoding_euc_kr[pointer] != 0U)
			return encoding_emit(out, wb_encoding_euc_kr[pointer]);

		/* An error; a second byte that is ASCII is then read again as a byte of its own. */
		error = encoding_emit_error(decoder, out);
		if (error != 0)
			return error;
		if (byte < 0x80)
			return encoding_step_euc_kr(decoder, byte, out);
		return 0;
	}

	/* ASCII is itself. */
	if (byte < 0x80)
		return encoding_emit(out, (uint32_t)byte);

	/* A lead byte waits for its second byte. */
	if (byte >= 0x81 && byte <= 0xFE) {
		decoder->lead = (unsigned)byte;
		return 0;
	}

	/* Any other byte is an error. */
	return encoding_emit_error(decoder, out);
}

/*
 * Finds the first pointer of an index whose code point is the one asked for.
 *
 * Pointers from skip_first to skip_last are not looked at (the standard
 * excludes some of the JIS X 0208 index); a negative skip_first looks at all.
 * Returns the pointer, or -1.
 */
static long
encoding_index_find(
	const uint16_t *index,
	size_t count,
	uint32_t code_point,
	long skip_first,
	long skip_last)
{
	size_t pointer;

	/* The index holds 16 bits of a code point; the others are not in it. */
	if (code_point > 0xFFFFU)
		return -1L;

	/* The first match. */
	for (pointer = 0; pointer < count; pointer++) {
		if (skip_first >= 0L && (long)pointer >= skip_first && (long)pointer <= skip_last)
			continue;
		if (index[pointer] == code_point)
			return (long)pointer;
	}
	return -1L;
}

/* Encodes one character of an encoding that keeps no state: the bytes are appended, or *mapped is set to 0 and nothing is. */
static int
encoding_encode_point(
	int encoding,
	uint32_t code_point,
	struct wb_buffer *out,
	int *mapped)
{
	/* The single-byte encodings share one encoder. */
	if (encoding >= WB_ENCODING_SINGLE_BYTE_FIRST
	    && encoding < WB_ENCODING_SINGLE_BYTE_FIRST + WB_ENCODING_SINGLE_BYTE_COUNT)
		return encoding_encode_single_byte(encoding, code_point, out, mapped);

	/* The others each have an encoder of their own. */
	switch (encoding) {
	case WB_ENCODING_X_USER_DEFINED:
		return encoding_encode_user_defined(code_point, out, mapped);
	case WB_ENCODING_SHIFT_JIS:
		return encoding_encode_shift_jis(code_point, out, mapped);
	case WB_ENCODING_EUC_JP:
		return encoding_encode_euc_jp(code_point, out, mapped);
	case WB_ENCODING_EUC_KR:
		return encoding_encode_euc_kr(code_point, out, mapped);
	case WB_ENCODING_GBK:
		return encoding_encode_gb18030(code_point, 1, out, mapped);
	case WB_ENCODING_GB18030:
		return encoding_encode_gb18030(code_point, 0, out, mapped);
	case WB_ENCODING_BIG5:
		return encoding_encode_big5(code_point, out, mapped);
	default:
		break;
	}

	/* An encoding that has no encoder holds nothing. */
	*mapped = 0;
	return 0;
}

/* Encodes one character of a single-byte encoding: ASCII is itself, the rest is found in the encoding's table. */
static int
encoding_encode_single_byte(
	int encoding,
	uint32_t code_point,
	struct wb_buffer *out,
	int *mapped)
{
	const uint16_t *table;
	size_t index;

	/* ASCII is the same in all of them. */
	if (code_point < 0x80U)
		return wb_buffer_append_byte(out, (unsigned char)code_point);

	/* The first byte whose table entry is the code point. */
	table = wb_encoding_single_byte[encoding - WB_ENCODING_SINGLE_BYTE_FIRST];
	for (index = 0; index < 128U; index++) {
		if (table[index] == code_point)
			return wb_buffer_append_byte(out, (unsigned char)(0x80U + index));
	}

	/* None has it. */
	*mapped = 0;
	return 0;
}

/* Encodes one character of x-user-defined: ASCII is itself, U+F780 to U+F7FF are the bytes 0x80 to 0xFF. */
static int
encoding_encode_user_defined(
	uint32_t code_point,
	struct wb_buffer *out,
	int *mapped)
{
	/* ASCII is itself. */
	if (code_point < 0x80U)
		return wb_buffer_append_byte(out, (unsigned char)code_point);

	/* The private use area is the bytes past ASCII. */
	if (code_point >= 0xF780U && code_point <= 0xF7FFU)
		return wb_buffer_append_byte(out, (unsigned char)(code_point - 0xF780U + 0x80U));

	/* Nothing else. */
	*mapped = 0;
	return 0;
}

/* Encodes one character of Shift_JIS: single bytes, the half-width katakana and pairs of the JIS X 0208 index. */
static int
encoding_encode_shift_jis(
	uint32_t code_point,
	struct wb_buffer *out,
	int *mapped)
{
	long pointer;
	unsigned lead;
	unsigned trail;
	unsigned offset;
	int error;

	/* ASCII and U+0080 are themselves. */
	if (code_point <= 0x80U)
		return wb_buffer_append_byte(out, (unsigned char)code_point);

	/* The yen sign and the overline take the places of two ASCII characters. */
	if (code_point == 0x00A5U)
		return wb_buffer_append_byte(out, 0x5C);
	if (code_point == 0x203EU)
		return wb_buffer_append_byte(out, 0x7E);

	/* The half-width katakana are the bytes 0xA1 to 0xDF. */
	if (code_point >= 0xFF61U && code_point <= 0xFF9FU)
		return wb_buffer_append_byte(out, (unsigned char)(code_point - 0xFF61U + 0xA1U));

	/* The minus sign is the full-width one. */
	if (code_point == 0x2212U)
		code_point = 0xFF0DU;

	/* The first pointer of the JIS X 0208 index that has it, but for the ones the decoder gives to the user-defined area. */
	pointer = encoding_index_find(wb_encoding_jis0208, wb_encoding_jis0208_count, code_point, ENCODING_SJIS_EXCLUDED_FIRST, ENCODING_SJIS_EXCLUDED_LAST);
	if (pointer < 0L) {
		*mapped = 0;
		return 0;
	}

	/* The pair of bytes the decoder reads as that pointer. */
	lead = (unsigned)(pointer / 188L);
	trail = (unsigned)(pointer % 188L);
	lead += lead < 0x1FU ? 0x81U : 0xC1U;
	offset = trail < 0x3FU ? 0x40U : 0x41U;
	error = wb_buffer_append_byte(out, (unsigned char)lead);
	if (error == 0)
		error = wb_buffer_append_byte(out, (unsigned char)(trail + offset));
	return error;
}

/* Encodes one character of EUC-JP: single bytes, the half-width katakana and pairs of the JIS X 0208 index. */
static int
encoding_encode_euc_jp(
	uint32_t code_point,
	struct wb_buffer *out,
	int *mapped)
{
	long pointer;
	int error;

	/* ASCII is itself. */
	if (code_point < 0x80U)
		return wb_buffer_append_byte(out, (unsigned char)code_point);

	/* The yen sign and the overline take the places of two ASCII characters. */
	if (code_point == 0x00A5U)
		return wb_buffer_append_byte(out, 0x5C);
	if (code_point == 0x203EU)
		return wb_buffer_append_byte(out, 0x7E);

	/* The half-width katakana follow 0x8E. */
	if (code_point >= 0xFF61U && code_point <= 0xFF9FU) {
		error = wb_buffer_append_byte(out, 0x8E);
		if (error == 0)
			error = wb_buffer_append_byte(out, (unsigned char)(code_point - 0xFF61U + 0xA1U));
		return error;
	}

	/* The minus sign is the full-width one. */
	if (code_point == 0x2212U)
		code_point = 0xFF0DU;

	/* The first pointer of the JIS X 0208 index that has it. */
	pointer = encoding_index_find(wb_encoding_jis0208, wb_encoding_jis0208_count, code_point, -1L, -1L);
	if (pointer < 0L) {
		*mapped = 0;
		return 0;
	}

	/* The pair of bytes the decoder reads as that pointer. */
	error = wb_buffer_append_byte(out, (unsigned char)(0xA1L + pointer / 94L));
	if (error == 0)
		error = wb_buffer_append_byte(out, (unsigned char)(0xA1L + pointer % 94L));
	return error;
}

/*
 * Encodes one character of ISO-2022-JP, which keeps the character set it
 * last selected in *set: an escape sequence is written before a character
 * of another set, and before a character reference that follows a JIS X
 * 0208 one.
 *
 * *code_point becomes U+FFFD for the controls the encoding cannot carry.
 */
static int
encoding_encode_iso2022(
	int *set,
	uint32_t *code_point,
	struct wb_buffer *out,
	int *mapped)
{
	long pointer;
	int error;

	/* The shift controls and escape are not text in any set: back to ASCII first when in JIS X 0208, so the reference that follows is not read as a pair. */
	if (*code_point == 0x0EU || *code_point == 0x0FU || *code_point == 0x1BU) {
		if (*set == ENCODE_SET_JIS0208) {
			*set = ENCODE_SET_ASCII;
			error = wb_buffer_append_string(out, "\033(B");
			if (error != 0)
				return error;
		}
		*code_point = ENCODING_REPLACEMENT_CHARACTER;
		*mapped = 0;
		return 0;
	}

	/* ASCII in the ASCII set. */
	if (*set == ENCODE_SET_ASCII && *code_point < 0x80U)
		return wb_buffer_append_byte(out, (unsigned char)*code_point);

	/* In the Roman set the yen sign and the overline are 0x5C and 0x7E, and the rest of ASCII is itself. */
	if (*set == ENCODE_SET_ROMAN) {
		if (*code_point < 0x80U && *code_point != 0x5CU && *code_point != 0x7EU)
			return wb_buffer_append_byte(out, (unsigned char)*code_point);
		if (*code_point == 0x00A5U)
			return wb_buffer_append_byte(out, 0x5C);
		if (*code_point == 0x203EU)
			return wb_buffer_append_byte(out, 0x7E);
	}

	/* ASCII from another set goes back to the ASCII set first. */
	if (*code_point < 0x80U) {
		*set = ENCODE_SET_ASCII;
		error = wb_buffer_append_string(out, "\033(B");
		if (error == 0)
			error = wb_buffer_append_byte(out, (unsigned char)*code_point);
		return error;
	}

	/* The yen sign and the overline are in the Roman set. */
	if (*code_point == 0x00A5U || *code_point == 0x203EU) {
		*set = ENCODE_SET_ROMAN;
		error = wb_buffer_append_string(out, "\033(J");
		if (error == 0)
			error = wb_buffer_append_byte(out, *code_point == 0x00A5U ? 0x5C : 0x7E);
		return error;
	}

	/* The minus sign is the full-width one; the half-width katakana are written as the full-width ones. */
	if (*code_point == 0x2212U)
		*code_point = 0xFF0DU;
	if (*code_point >= 0xFF61U && *code_point <= 0xFF9FU)
		*code_point = encoding_iso2022_katakana[*code_point - 0xFF61U];

	/* The first pointer of the JIS X 0208 index that has it. */
	pointer = encoding_index_find(wb_encoding_jis0208, wb_encoding_jis0208_count, *code_point, -1L, -1L);
	if (pointer < 0L) {
		/* A character that is not in the index becomes a reference, which is ASCII: out of the JIS X 0208 set first. */
		if (*set == ENCODE_SET_JIS0208) {
			*set = ENCODE_SET_ASCII;
			error = wb_buffer_append_string(out, "\033(B");
			if (error != 0)
				return error;
		}
		*mapped = 0;
		return 0;
	}

	/* The JIS X 0208 set, selected when the last character was of another. */
	if (*set != ENCODE_SET_JIS0208) {
		*set = ENCODE_SET_JIS0208;
		error = wb_buffer_append_string(out, "\033$B");
		if (error != 0)
			return error;
	}

	/* The pair of bytes the decoder reads as that pointer. */
	error = wb_buffer_append_byte(out, (unsigned char)(0x21L + pointer / 94L));
	if (error == 0)
		error = wb_buffer_append_byte(out, (unsigned char)(0x21L + pointer % 94L));
	return error;
}

/* Encodes one character of EUC-KR: ASCII and pairs of the index. */
static int
encoding_encode_euc_kr(
	uint32_t code_point,
	struct wb_buffer *out,
	int *mapped)
{
	long pointer;
	int error;

	/* ASCII is itself. */
	if (code_point < 0x80U)
		return wb_buffer_append_byte(out, (unsigned char)code_point);

	/* The first pointer of the index that has it. */
	pointer = encoding_index_find(wb_encoding_euc_kr, wb_encoding_euc_kr_count, code_point, -1L, -1L);
	if (pointer < 0L) {
		*mapped = 0;
		return 0;
	}

	/* The pair of bytes the decoder reads as that pointer. */
	error = wb_buffer_append_byte(out, (unsigned char)(0x81L + pointer / 190L));
	if (error == 0)
		error = wb_buffer_append_byte(out, (unsigned char)(0x41L + pointer % 190L));
	return error;
}

/*
 * Encodes one character of gb18030, or of GBK (which is the same but for
 * the euro sign, and holds no four-byte sequence).
 */
static int
encoding_encode_gb18030(
	uint32_t code_point,
	int gbk,
	struct wb_buffer *out,
	int *mapped)
{
	long pointer;
	unsigned trail;
	unsigned offset;
	size_t side;
	size_t low;
	size_t high;
	size_t middle;
	int error;

	/* ASCII is itself. */
	if (code_point < 0x80U)
		return wb_buffer_append_byte(out, (unsigned char)code_point);

	/* One private use character is left out of both. */
	if (code_point == 0xE5E5U) {
		*mapped = 0;
		return 0;
	}

	/* GBK has the euro sign as a byte of its own. */
	if (gbk && code_point == 0x20ACU)
		return wb_buffer_append_byte(out, 0x80);

	/* The private use code points of the side table: their pair of bytes. */
	for (side = 0; side < sizeof(encoding_gb18030_side) / sizeof(encoding_gb18030_side[0]); side++) {
		if (encoding_gb18030_side[side].code_point == code_point) {
			error = wb_buffer_append_byte(out, (unsigned char)(encoding_gb18030_side[side].bytes >> 8));
			if (error == 0)
				error = wb_buffer_append_byte(out, (unsigned char)(encoding_gb18030_side[side].bytes & 0xFFU));
			return error;
		}
	}

	/* The first pointer of the index that has it: two bytes. */
	pointer = encoding_index_find(wb_encoding_gb18030, wb_encoding_gb18030_count, code_point, -1L, -1L);
	if (pointer >= 0L) {
		trail = (unsigned)(pointer % 190L);
		offset = trail < 0x3FU ? 0x40U : 0x41U;
		error = wb_buffer_append_byte(out, (unsigned char)(0x81L + pointer / 190L));
		if (error == 0)
			error = wb_buffer_append_byte(out, (unsigned char)(trail + offset));
		return error;
	}

	/* GBK has no four-byte sequences. */
	if (gbk) {
		*mapped = 0;
		return 0;
	}

	/* The pointer of the four-byte ranges: one exception, the supplementary planes, or the last range at or before the code point. */
	if (code_point == 0xE7C7U) {
		pointer = 7457L;
	} else if (code_point >= 0x10000U) {
		pointer = 189000L + (long)(code_point - 0x10000U);
	} else {
		low = 0;
		high = wb_encoding_gb18030_ranges_count;
		while (high - low > 1U) {
			middle = low + (high - low) / 2U;
			if (wb_encoding_gb18030_ranges[middle][1] <= code_point)
				low = middle;
			else
				high = middle;
		}
		pointer = (long)wb_encoding_gb18030_ranges[low][0] + (long)(code_point - wb_encoding_gb18030_ranges[low][1]);
	}

	/* The four bytes the decoder reads as that pointer. */
	error = wb_buffer_append_byte(out, (unsigned char)(0x81L + pointer / 12600L));
	if (error == 0)
		error = wb_buffer_append_byte(out, (unsigned char)(0x30L + pointer % 12600L / 1260L));
	if (error == 0)
		error = wb_buffer_append_byte(out, (unsigned char)(0x81L + pointer % 1260L / 10L));
	if (error == 0)
		error = wb_buffer_append_byte(out, (unsigned char)(0x30L + pointer % 10L));
	return error;
}

/* Returns the code point of a pointer of the Big5 index (the flag of plane 2 adds what the 16 bits kept leave out), or 0 for a pointer that has none. */
static uint32_t
encoding_big5_point(
	size_t pointer)
{
	uint32_t code_point;

	/* A pointer that has none. */
	code_point = wb_encoding_big5[pointer];
	if (code_point == 0U)
		return 0;

	/* The flag. */
	if ((wb_encoding_big5_plane2[pointer >> 3] >> (pointer & 7U)) & 1U)
		code_point += 0x20000U;
	return code_point;
}

/* Encodes one character of Big5: ASCII and pairs of the index. */
static int
encoding_encode_big5(
	uint32_t code_point,
	struct wb_buffer *out,
	int *mapped)
{
	size_t pointer;
	size_t found;
	unsigned trail;
	unsigned offset;
	int last;
	int error;

	/* ASCII is itself. */
	if (code_point < 0x80U)
		return wb_buffer_append_byte(out, (unsigned char)code_point);

	/* Six characters have more than one pointer, and the last is the one the standard takes. */
	last = code_point == 0x2550U || code_point == 0x255EU || code_point == 0x2561U || code_point == 0x256AU
	    || code_point == 0x5341U || code_point == 0x5345U;

	/* The first pointer (or that last one) of the index, from the pointer the lead byte 0xA1 starts. */
	found = 0;
	for (pointer = ENCODING_BIG5_FIRST; pointer < wb_encoding_big5_count; pointer++) {
		if (encoding_big5_point(pointer) != code_point)
			continue;
		found = pointer;
		if (!last)
			break;
	}
	if (found == 0) {
		*mapped = 0;
		return 0;
	}

	/* The pair of bytes the decoder reads as that pointer. */
	trail = (unsigned)(found % 157U);
	offset = trail < 0x3FU ? 0x40U : 0x62U;
	error = wb_buffer_append_byte(out, (unsigned char)(0x81U + found / 157U));
	if (error == 0)
		error = wb_buffer_append_byte(out, (unsigned char)(trail + offset));
	return error;
}
