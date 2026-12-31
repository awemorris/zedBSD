/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Character set conversion between UTF-8, UTF-16, ISO-8859-1 and ASCII.
 *
 * Names are matched without regard to case:
 *
 *	UTF-8		"UTF-8", "UTF8"
 *	ASCII		"ASCII", "US-ASCII", "ANSI_X3.4-1968", "646"
 *	ISO-8859-1	"ISO-8859-1", "ISO8859-1", "ISO_8859-1",
 *			"ISO_8859-1:1987", "ISO-IR-100", "LATIN1", "L1",
 *			"IBM819", "CP819", "CSISOLATIN1"
 *	UTF-16		"UTF-16", "UTF16", "CSUTF16"
 *	UTF-16BE	"UTF-16BE", "UTF16BE", "CSUTF16BE"
 *	UTF-16LE	"UTF-16LE", "UTF16LE", "CSUTF16LE"
 *
 * An empty name means the character set of the locale, which is UTF-8.
 * ISO-8859-1 is not windows-1252: the bytes 80 to 9F are the C1 controls.
 *
 * The target name may carry the suffixes other systems accept.  With
 * //TRANSLIT a character the target cannot hold becomes '?'; with //IGNORE
 * it is left out, and so is input that is not valid in its character set.
 * Either way the character is counted in the return value as a conversion
 * that cannot be undone.  Without them, such a character stops the
 * conversion with EILSEQ.
 *
 * UTF-8 input is checked as strictly as the standard asks: no overlong forms,
 * no surrogates, nothing above U+10FFFF.  UTF-16 input may not hold one half
 * of a surrogate pair without the other.
 *
 * UTF-16BE and UTF-16LE neither read nor write a byte order mark: U+FEFF at
 * the start is an ordinary character.  UTF-16 input takes its byte order from
 * a mark at the start, which is not converted, and is big-endian without one
 * (RFC 2781).  UTF-16 output is big-endian and starts with one mark, written
 * before the first character, so that input with no character gives no output.
 * A call without input brings back the state the descriptor was opened with.
 */

#include <errno.h>
#include <iconv.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum charset {
	CHARSET_UTF8,
	CHARSET_ASCII,
	CHARSET_LATIN1,
	CHARSET_UTF16,
	CHARSET_UTF16BE,
	CHARSET_UTF16LE
};

#define ICONV_TRANSLIT	0x01U
#define ICONV_IGNORE	0x02U

/* One open conversion. */
struct iconv_state {
	/* The character sets named when the descriptor was opened. */
	enum charset from;
	enum charset to;
	unsigned flags;

	/*
	 * The character set being read.  CHARSET_UTF16 means the start of the
	 * input, where a byte order mark has not been looked for yet.
	 */
	enum charset source;

	/* The character set being written, always with a known byte order. */
	enum charset target;

	/* Nonzero while the byte order mark of UTF-16 output is still to write. */
	int mark_due;
};

static int parse_name(const char *name, enum charset *charset,
		      unsigned *flags);
static void start_conversion(struct iconv_state *state);
static int read_mark(struct iconv_state *state, const unsigned char *input,
		     size_t length, size_t *used);
static int decode(enum charset charset, const unsigned char *input,
		  size_t length, unsigned *code, size_t *used);
static int decode_utf16(enum charset charset, const unsigned char *input,
			size_t length, unsigned *code, size_t *used);
static size_t encode(enum charset charset, unsigned code,
		     unsigned char *output);

/*
 * Reads one character set name and the suffixes after it.
 * Returns 0, or -1 for a name this library does not convert.
 */
static int
parse_name(
	const char *name,
	enum charset *charset,
	unsigned *flags)
{
	static const struct {
		const char *name;
		enum charset charset;
	} names[] = {
		{ "", CHARSET_UTF8 },
		{ "UTF-8", CHARSET_UTF8 },
		{ "UTF8", CHARSET_UTF8 },
		{ "ASCII", CHARSET_ASCII },
		{ "US-ASCII", CHARSET_ASCII },
		{ "ANSI_X3.4-1968", CHARSET_ASCII },
		{ "646", CHARSET_ASCII },
		{ "ISO-8859-1", CHARSET_LATIN1 },
		{ "ISO8859-1", CHARSET_LATIN1 },
		{ "ISO_8859-1", CHARSET_LATIN1 },
		{ "ISO_8859-1:1987", CHARSET_LATIN1 },
		{ "ISO-IR-100", CHARSET_LATIN1 },
		{ "LATIN1", CHARSET_LATIN1 },
		{ "L1", CHARSET_LATIN1 },
		{ "IBM819", CHARSET_LATIN1 },
		{ "CP819", CHARSET_LATIN1 },
		{ "CSISOLATIN1", CHARSET_LATIN1 },
		{ "UTF-16", CHARSET_UTF16 },
		{ "UTF16", CHARSET_UTF16 },
		{ "CSUTF16", CHARSET_UTF16 },
		{ "UTF-16BE", CHARSET_UTF16BE },
		{ "UTF16BE", CHARSET_UTF16BE },
		{ "CSUTF16BE", CHARSET_UTF16BE },
		{ "UTF-16LE", CHARSET_UTF16LE },
		{ "UTF16LE", CHARSET_UTF16LE },
		{ "CSUTF16LE", CHARSET_UTF16LE },
	};
	const char *suffix;
	size_t length;
	size_t i;

	/* Splits the name from its suffixes. */
	suffix = strstr(name, "//");
	length = suffix != NULL ? (size_t)(suffix - name) : strlen(name);

	/* Reads the suffixes, each introduced by "//". */
	*flags = 0;
	while (suffix != NULL) {
		suffix += 2;
		if (strncasecmp(suffix, "TRANSLIT", 8) == 0 &&
		    (suffix[8] == '\0' || suffix[8] == '/'))
			*flags |= ICONV_TRANSLIT;
		else if (strncasecmp(suffix, "IGNORE", 6) == 0 &&
			 (suffix[6] == '\0' || suffix[6] == '/'))
			*flags |= ICONV_IGNORE;
		else if (*suffix != '\0')
			return -1;
		suffix = strstr(suffix, "//");
	}

	/* Finds the character set. */
	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		if (strlen(names[i].name) == length &&
		    strncasecmp(names[i].name, name, length) == 0) {
			*charset = names[i].charset;
			return 0;
		}
	}
	return -1;
}

/* Puts a descriptor at the start of its input and of its output. */
static void
start_conversion(
	struct iconv_state *state)
{
	/* Both sides are the character sets the descriptor was opened with. */
	state->source = state->from;
	state->target = state->to;
	state->mark_due = 0;

	/* UTF-16 output is big-endian, and says so with a mark. */
	if (state->to == CHARSET_UTF16) {
		state->target = CHARSET_UTF16BE;
		state->mark_due = 1;
	}
}

/*
 * Settles the byte order of UTF-16 input from its first two bytes.
 *
 * Returns 0 with the order in the state and *used counting the bytes of the
 * mark, which is 0 when there is none, or EINVAL when only one byte is there.
 */
static int
read_mark(
	struct iconv_state *state,
	const unsigned char *input,
	size_t length,
	size_t *used)
{
	/* One byte does not tell; the state stays at the start. */
	if (length < 2)
		return EINVAL;

	/* A mark gives the order and is eaten; without one it is big-endian. */
	if (input[0] == 0xffU && input[1] == 0xfeU) {
		state->source = CHARSET_UTF16LE;
		*used = 2;
	} else if (input[0] == 0xfeU && input[1] == 0xffU) {
		state->source = CHARSET_UTF16BE;
		*used = 2;
	} else {
		state->source = CHARSET_UTF16BE;
		*used = 0;
	}

	/* Succeeded: the byte order is settled. */
	return 0;
}

/*
 * Reads one character from the input.
 *
 * Returns 0 with the character and the bytes it took, EINVAL when the input
 * ends inside a character that could still be valid, or EILSEQ when it is
 * not valid at all (then *used is how many bytes to skip past it).
 */
static int
decode(
	enum charset charset,
	const unsigned char *input,
	size_t length,
	unsigned *code,
	size_t *used)
{
	unsigned value;
	unsigned minimum;
	size_t need;
	size_t i;
	int error;

	/* In ISO-8859-1 the byte value is the character number. */
	if (charset == CHARSET_LATIN1) {
		*used = 1;
		*code = input[0];
		return 0;
	}

	/* UTF-16 goes by pairs of bytes, so the first byte alone says nothing. */
	if (charset == CHARSET_UTF16BE || charset == CHARSET_UTF16LE) {
		error = decode_utf16(charset, input, length, code, used);
		if (error != 0)
			return error;
		return 0;
	}

	/* An ASCII byte is its own character; a byte with the top bit is not ASCII. */
	*used = 1;
	if (input[0] < 0x80U) {
		*code = input[0];
		return 0;
	}
	if (charset == CHARSET_ASCII)
		return EILSEQ;

	/* Finds the length of the UTF-8 sequence from its lead byte. */
	if (input[0] >= 0xc2U && input[0] <= 0xdfU) {
		need = 2;
		value = input[0] & 0x1fU;
		minimum = 0x80U;
	} else if (input[0] >= 0xe0U && input[0] <= 0xefU) {
		need = 3;
		value = input[0] & 0x0fU;
		minimum = 0x800U;
	} else if (input[0] >= 0xf0U && input[0] <= 0xf4U) {
		need = 4;
		value = input[0] & 0x07U;
		minimum = 0x10000U;
	} else {
		return EILSEQ;
	}

	/* Takes the continuation bytes that are there. */
	for (i = 1; i < need; i++) {
		if (i >= length)
			return EINVAL;
		if ((input[i] & 0xc0U) != 0x80U) {
			*used = i;
			return EILSEQ;
		}
		value = value << 6 | (input[i] & 0x3fU);

		/* Rejects an overlong form or a surrogate as soon as it shows. */
		if (i == 1 && need == 3 &&
		    ((input[0] == 0xe0U && input[1] < 0xa0U) ||
		     (input[0] == 0xedU && input[1] >= 0xa0U))) {
			*used = 1;
			return EILSEQ;
		}
		if (i == 1 && need == 4 &&
		    ((input[0] == 0xf0U && input[1] < 0x90U) ||
		     (input[0] == 0xf4U && input[1] >= 0x90U))) {
			*used = 1;
			return EILSEQ;
		}
	}

	/* The checks above already keep the value in range; this says so. */
	if (value < minimum || value > 0x10ffffU ||
	    (value >= 0xd800U && value <= 0xdfffU)) {
		*used = need;
		return EILSEQ;
	}
	*code = value;
	*used = need;
	return 0;
}

/*
 * Reads one character of UTF-16 in the byte order the character set names.
 * Returns as decode() does.
 */
static int
decode_utf16(
	enum charset charset,
	const unsigned char *input,
	size_t length,
	unsigned *code,
	size_t *used)
{
	unsigned high;
	unsigned low;

	/* A character starts with one unit of two bytes. */
	*used = 2;
	if (length < 2)
		return EINVAL;

	/* Puts the unit together in the byte order of the input. */
	if (charset == CHARSET_UTF16LE)
		high = (unsigned)input[1] << 8 | input[0];
	else
		high = (unsigned)input[0] << 8 | input[1];

	/* A unit that is not a surrogate is the character itself. */
	if (high < 0xd800U || high > 0xdfffU) {
		*code = high;
		return 0;
	}

	/* A pair may not start with its low half. */
	if (high >= 0xdc00U)
		return EILSEQ;

	/* The low half has not all arrived. */
	if (length < 4)
		return EINVAL;

	/* Puts the second unit together the same way. */
	if (charset == CHARSET_UTF16LE)
		low = (unsigned)input[3] << 8 | input[2];
	else
		low = (unsigned)input[2] << 8 | input[3];

	/* Only the high half is skipped when no low half follows it. */
	if (low < 0xdc00U || low > 0xdfffU)
		return EILSEQ;

	/* Succeeded: the two halves name a character above U+FFFF. */
	*code = 0x10000U + ((high - 0xd800U) << 10) + (low - 0xdc00U);
	*used = 4;
	return 0;
}

/*
 * Writes one character, returning the bytes it takes, or 0 when the
 * character set cannot hold it.  output has room for four bytes.
 */
static size_t
encode(
	enum charset charset,
	unsigned code,
	unsigned char *output)
{
	unsigned high;
	unsigned low;
	unsigned char swapped;
	size_t written;
	size_t i;

	/* ASCII holds only the first 128 characters. */
	if (charset == CHARSET_ASCII) {
		if (code >= 0x80U)
			return 0;
		output[0] = (unsigned char)code;
		return 1;
	}

	/* ISO-8859-1 holds only the first 256 characters. */
	if (charset == CHARSET_LATIN1) {
		if (code >= 0x100U)
			return 0;
		output[0] = (unsigned char)code;
		return 1;
	}

	/* UTF-16 takes one unit, or a surrogate pair above U+FFFF. */
	if (charset == CHARSET_UTF16BE || charset == CHARSET_UTF16LE) {
		/* Writes the units big-endian. */
		if (code < 0x10000U) {
			output[0] = (unsigned char)(code >> 8);
			output[1] = (unsigned char)(code & 0xffU);
			written = 2;
		} else {
			high = 0xd800U | (code - 0x10000U) >> 10;
			low = 0xdc00U | ((code - 0x10000U) & 0x3ffU);
			output[0] = (unsigned char)(high >> 8);
			output[1] = (unsigned char)(high & 0xffU);
			output[2] = (unsigned char)(low >> 8);
			output[3] = (unsigned char)(low & 0xffU);
			written = 4;
		}

		/* Little-endian swaps the two bytes of each unit. */
		if (charset == CHARSET_UTF16LE) {
			for (i = 0; i < written; i += 2) {
				swapped = output[i];
				output[i] = output[i + 1];
				output[i + 1] = swapped;
			}
		}

		/* Succeeded: reports the bytes of the units. */
		return written;
	}

	/* UTF-8 takes one to four bytes. */
	if (code < 0x80U) {
		output[0] = (unsigned char)code;
		return 1;
	}
	if (code < 0x800U) {
		output[0] = (unsigned char)(0xc0U | code >> 6);
		output[1] = (unsigned char)(0x80U | (code & 0x3fU));
		return 2;
	}
	if (code < 0x10000U) {
		output[0] = (unsigned char)(0xe0U | code >> 12);
		output[1] = (unsigned char)(0x80U | (code >> 6 & 0x3fU));
		output[2] = (unsigned char)(0x80U | (code & 0x3fU));
		return 3;
	}
	output[0] = (unsigned char)(0xf0U | code >> 18);
	output[1] = (unsigned char)(0x80U | (code >> 12 & 0x3fU));
	output[2] = (unsigned char)(0x80U | (code >> 6 & 0x3fU));
	output[3] = (unsigned char)(0x80U | (code & 0x3fU));
	return 4;
}

/*
 * Opens a conversion from one character set to another.
 */
iconv_t
iconv_open(
	const char *tocode,
	const char *fromcode)
{
	struct iconv_state *state;
	enum charset from;
	enum charset to;
	unsigned from_flags;
	unsigned to_flags;

	/* Accepts only the character sets this library converts. */
	if (tocode == NULL || fromcode == NULL ||
	    parse_name(tocode, &to, &to_flags) != 0 ||
	    parse_name(fromcode, &from, &from_flags) != 0) {
		errno = EINVAL;
		return (iconv_t)-1;
	}

	/* Keeps the pair; the suffixes are read from the target name. */
	state = malloc(sizeof(*state));
	if (state == NULL)
		return (iconv_t)-1;
	state->from = from;
	state->to = to;
	state->flags = to_flags;
	start_conversion(state);
	return state;
}

/*
 * Converts as much of the input as fits in the output.
 *
 * Returns the number of characters converted in a way that cannot be undone,
 * or (size_t)-1 with errno: E2BIG when the output is full, EILSEQ at input
 * that cannot be converted, EINVAL when the input ends inside a character.
 * The pointers and counts are left just past what was converted.  A call
 * without input returns 0 and brings back the state of a new descriptor.
 */
size_t
iconv(
	iconv_t descriptor,
	char **__restrict inbuf,
	size_t *__restrict inbytesleft,
	char **__restrict outbuf,
	size_t *__restrict outbytesleft)
{
	struct iconv_state *state = descriptor;
	const unsigned char *input;
	unsigned char *output;
	unsigned char bytes[4];
	size_t in_left;
	size_t out_left;
	size_t irreversible = 0;
	size_t used;
	size_t written;
	unsigned code;
	int lossy;
	int error = 0;

	/* Rejects a descriptor that iconv_open() did not return. */
	if (state == NULL || descriptor == (iconv_t)-1) {
		errno = EBADF;
		return (size_t)-1;
	}

	/* With no input the descriptor starts over; nothing is written. */
	if (inbuf == NULL || *inbuf == NULL) {
		start_conversion(state);
		return 0;
	}

	/* Rejects a call with nowhere to count the input or put the output. */
	if (inbytesleft == NULL || outbuf == NULL || *outbuf == NULL ||
	    outbytesleft == NULL) {
		errno = EINVAL;
		return (size_t)-1;
	}

	input = (const unsigned char *)*inbuf;
	in_left = *inbytesleft;
	output = (unsigned char *)*outbuf;
	out_left = *outbytesleft;

	/* The start of UTF-16 input settles its byte order and eats the mark. */
	if (in_left > 0 && state->source == CHARSET_UTF16) {
		error = read_mark(state, input, in_left, &used);
		if (error == 0) {
			input += used;
			in_left -= used;
		}
	}

	/* Converts one character at a time. */
	while (error == 0 && in_left > 0) {
		error = decode(state->source, input, in_left, &code, &used);

		/* Input that ends inside a character waits for more. */
		if (error == EINVAL)
			break;

		/* Invalid input is skipped with //IGNORE and stops otherwise. */
		if (error == EILSEQ) {
			if ((state->flags & ICONV_IGNORE) == 0)
				break;
			input += used;
			in_left -= used;
			irreversible++;
			error = 0;
			continue;
		}

		/* A character the target cannot hold is replaced, left out or refused. */
		written = encode(state->target, code, bytes);
		lossy = written == 0;
		if (lossy) {
			if ((state->flags & ICONV_TRANSLIT) != 0) {
				bytes[0] = '?';
				written = 1;
			} else if ((state->flags & ICONV_IGNORE) != 0) {
				input += used;
				in_left -= used;
				irreversible++;
				continue;
			} else {
				error = EILSEQ;
				break;
			}
		}

		/*
		 * The byte order mark goes out once, before the first character
		 * and apart from it: an output of four bytes then still holds a
		 * surrogate pair on the next call.
		 */
		if (state->mark_due) {
			if (out_left < 2) {
				error = E2BIG;
				break;
			}
			output[0] = 0xfeU;
			output[1] = 0xffU;
			output += 2;
			out_left -= 2;
			state->mark_due = 0;
		}

		/* Stops before a character that does not fit, leaving it unread. */
		if (written > out_left) {
			error = E2BIG;
			break;
		}
		memcpy(output, bytes, written);
		output += written;
		out_left -= written;
		input += used;
		in_left -= used;
		if (lossy)
			irreversible++;
	}

	/* Leaves the caller's pointers just past what was converted. */
	*inbuf = (char *)input;
	*inbytesleft = in_left;
	*outbuf = (char *)output;
	*outbytesleft = out_left;
	if (error != 0) {
		errno = error;
		return (size_t)-1;
	}
	return irreversible;
}

/*
 * Closes a conversion.
 */
int
iconv_close(
	iconv_t descriptor)
{
	/* Rejects a descriptor that iconv_open() did not return. */
	if (descriptor == NULL || descriptor == (iconv_t)-1) {
		errno = EBADF;
		return -1;
	}
	free(descriptor);
	return 0;
}
