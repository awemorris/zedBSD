/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The answers about a media type (canPlayType, MediaSource.isTypeSupported).
 *
 * A type is read in one pass over the bytes it is given: the MIME type and
 * its parameters (RFC 9110 5.6, 8.3.1), then the first "codecs" parameter
 * (RFC 6381) is split into items and each item is judged.  Nothing is
 * allocated; the one copy made is the unescaped codecs value, which lives in
 * a buffer on the caller's stack.
 *
 * Whether VP9 is taken is one value of the process, which the page's side
 * sets once it has asked the hardware; this file does not ask it.  The
 * picture the hardware decodes of H.264 is kept beside it for decodingInfo;
 * no type's answer reads it.
 */

#include "base/base.h"
#include "base/media-type.h"

#include "userland/desktop/portable.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

/* The container a MIME type names: the value media_container_of reports. */
#define CONTAINER_NONE		0U	/* a MIME type that is not taken */
#define CONTAINER_VIDEO_MP4	1U	/* video/mp4 */
#define CONTAINER_AUDIO_MP4	2U	/* audio/mp4 */
#define CONTAINER_AUDIO_M4A	3U	/* audio/x-m4a */
#define CONTAINER_VIDEO_MKV	4U	/* video/x-matroska */
#define CONTAINER_AUDIO_WAV	5U	/* audio/wav, audio/wave, audio/x-wav, audio/vnd.wave */
#define CONTAINER_AUDIO_MPEG	6U	/* audio/mpeg, audio/mp3, audio/x-mp3 */
#define CONTAINER_AUDIO_FLAC	7U	/* audio/flac, audio/x-flac */
#define CONTAINER_AUDIO_OGG	8U	/* audio/ogg */
#define CONTAINER_AUDIO_WEBM	9U	/* audio/webm */
#define CONTAINER_VIDEO_WEBM	10U	/* video/webm */

/* What one codecs item is: the value media_classify_item reports. */
#define ITEM_NO			0U	/* a codec that is not decoded */
#define ITEM_OK			1U	/* a codec that is decoded */
#define ITEM_AMBIGUOUS		2U	/* a form that names a codec but not whether it can be decoded */

/* The H.264 profiles (profile_idc) the decoders have: Baseline, Main and High. */
#define AVC_PROFILE_BASELINE	0x42U
#define AVC_PROFILE_MAIN	0x4dU
#define AVC_PROFILE_HIGH	0x64U

/* The highest H.264 level (level_idc) decoded: 5.1. */
#define AVC_LEVEL_MAX		0x33U

/* The largest width or height of a hardware picture that is kept: each takes 16 bits of the value. */
#define HARDWARE_SIZE_MAX	0xffffU

/* The fields a vp09 codecs item may have after "vp09": the profile, level and bit depth are required, five more are optional. */
#define VP9_FIELDS_MIN		3U
#define VP9_FIELDS_MAX		8U

/*
 * Where a type's parse stands.
 *
 * One cursor lives for the one call that reads the type; it never owns the
 * bytes.
 */
struct media_cursor {
	const char *text;	/* the bytes of the type */
	size_t length;		/* how many there are */
	size_t position;	/* the next byte to read; length when all are read */
};

/*
 * The codecs parameter a type carries.
 *
 * Only the first codecs parameter is kept; the value is stored unescaped so
 * that a quoted value is judged by what it says.  The buffer is as long as
 * the longest type, which no value can exceed.
 */
struct media_codecs {
	char text[MEDIA_TYPE_TEXT_MAX + 1U];	/* the unescaped value */
	size_t length;				/* how many bytes of text */
	int seen;				/* 1 once a codecs parameter has been read, even an empty one */
};

/*
 * The characters RFC 9110 calls tchar besides letters and digits.
 *
 * A byte is a token character when it is one of these or a letter or digit.
 */
static const char media_token_symbols[] = "!#$%&'*+-.^_`|~";

/* The largest VP9 picture the hardware decodes, the width in the high 16 bits and the height in the low ones; 0 while VP9 is not taken. */
static uint32_t media_vp9_size;

/* The largest H.264 picture the hardware decodes, packed as media_vp9_size is; 0 where there is no such hardware or none has been asked. */
static uint32_t media_h264_hardware_size;

static int media_is_token_char(unsigned char byte);
static int media_is_ows(unsigned char byte);
static int media_hex_value(unsigned char byte);
static int media_equals_nocase(const char *text, size_t length, const char *name);
static int media_equals_exact(const char *text, size_t length, const char *name);
static void media_skip_ows(struct media_cursor *cursor);
static int media_read_token(struct media_cursor *cursor, const char **start, size_t *length);
static int media_read_quoted(struct media_cursor *cursor, char *out, size_t *out_length);
static int media_parse(const char *text, size_t length, unsigned *container, struct media_codecs *codecs);
static unsigned media_container_of(const char *type, size_t type_length, const char *subtype, size_t subtype_length);
static unsigned media_classify_item(const char *item, size_t length, unsigned *kind);
static unsigned media_judge(unsigned container, const struct media_codecs *codecs, int vp9, unsigned *kinds, int *opus);
static int media_is_vp9(const char *item, size_t length);
static int media_is_opus(const char *item, size_t length, unsigned container);
static void media_size_store(uint32_t *value, uint32_t width, uint32_t height);
static int media_size_load(const uint32_t *value, uint32_t *width, uint32_t *height);

/*
 * Answers a type for a use.
 *
 * Every well-formed question gets an answer; a type that does not parse or
 * that names something not decoded is NO.
 */
int
wb_media_type_check(
	const char *text,
	size_t length,
	unsigned use,
	unsigned *answer,
	unsigned *kinds)
{
	struct media_codecs codecs;
	unsigned container;
	unsigned judged;
	unsigned judged_kinds;
	uint32_t vp9_width;
	uint32_t vp9_height;
	int parsed;
	int opus;
	int webm;
	int vp9;

	/* Refuses a question that cannot be answered at all. */
	if (answer == NULL || kinds == NULL)
		return EINVAL;
	if (text == NULL && length > 0U)
		return EINVAL;
	if (use != MEDIA_TYPE_PLAY && use != MEDIA_TYPE_MSE)
		return EINVAL;

	/* Starts from NO, the answer every path that does not succeed gives. */
	*answer = MEDIA_TYPE_NO;
	*kinds = 0U;

	/* Answers NO to an empty type and to one longer than is read. */
	if (length == 0U || length > MEDIA_TYPE_TEXT_MAX)
		return 0;

	/* Reads the MIME type and the first codecs parameter. */
	codecs.length = 0U;
	codecs.seen = 0;
	container = CONTAINER_NONE;
	parsed = media_parse(text, length, &container, &codecs);
	if (parsed == 0)
		return 0;

	/* Judges the container and the codecs together, VP9 by what the process knows at this moment. */
	judged_kinds = 0U;
	opus = 0;
	vp9 = wb_media_type_vp9(&vp9_width, &vp9_height);
	judged = media_judge(container, &codecs, vp9, &judged_kinds, &opus);

	/* Answers NO when the container or an item is not decoded. */
	if (judged == MEDIA_TYPE_NO)
		return 0;

	/* Media Source Extensions take only a full answer, so a maybe is a no. */
	if (use == MEDIA_TYPE_MSE) {
		if (judged != MEDIA_TYPE_PROBABLY)
			return 0;
		webm = container == CONTAINER_AUDIO_WEBM || container == CONTAINER_VIDEO_WEBM;
		if (container != CONTAINER_VIDEO_MP4 && container != CONTAINER_AUDIO_MP4 && !webm)
			return 0;

		/* Opus is taken in a WebM stream only: the MP4 byte stream parser does not take it. */
		if (opus != 0 && !webm)
			return 0;
	}

	/* Publishes the answer and the kinds the type names. */
	*answer = judged;
	*kinds = judged_kinds;

	/* Succeeded: the type is answered. */
	return 0;
}

/*
 * Keeps the largest VP9 picture the hardware decodes; a zero side takes VP9
 * back.
 */
void
wb_media_type_vp9_set(
	uint32_t width,
	uint32_t height)
{
	/* The value the types' answers read. */
	media_size_store(&media_vp9_size, width, height);
}

/*
 * Reports the largest VP9 picture, and whether VP9 is taken.
 */
int
wb_media_type_vp9(
	uint32_t *width,
	uint32_t *height)
{
	int taken;

	/* The value the hardware's answer set. */
	taken = media_size_load(&media_vp9_size, width, height);

	/* Succeeded: whether VP9 is taken. */
	return taken;
}

/*
 * Keeps the largest H.264 picture the hardware decodes; a zero side says
 * there is no such hardware.
 */
void
wb_media_type_h264_hardware_set(
	uint32_t width,
	uint32_t height)
{
	/* The value decodingInfo reads. */
	media_size_store(&media_h264_hardware_size, width, height);
}

/*
 * Reports the largest H.264 picture the hardware decodes, and whether there
 * is such hardware.
 */
int
wb_media_type_h264_hardware(
	uint32_t *width,
	uint32_t *height)
{
	int present;

	/* The value the hardware's answer set. */
	present = media_size_load(&media_h264_hardware_size, width, height);

	/* Succeeded: whether the hardware decodes H.264. */
	return present;
}

/* Publishes a picture's two sides as one value, or 0 when either is 0, for any thread. */
static void
media_size_store(
	uint32_t *value,
	uint32_t width,
	uint32_t height)
{
	uint32_t size;

	/* Each side within its 16 bits. */
	if (width > HARDWARE_SIZE_MAX)
		width = HARDWARE_SIZE_MAX;
	if (height > HARDWARE_SIZE_MAX)
		height = HARDWARE_SIZE_MAX;

	/* One value of both sides. */
	size = 0U;
	if (width != 0U && height != 0U)
		size = (width << 16) | height;
	portable_atomic_store(value, size, PORTABLE_RELEASE);
}

/* Reads the two sides media_size_store published: 1, or 0 with both 0. */
static int
media_size_load(
	const uint32_t *value,
	uint32_t *width,
	uint32_t *height)
{
	uint32_t size;

	/* Both sides from one read, so that they are of one answer. */
	size = portable_atomic_load(value, PORTABLE_ACQUIRE);
	*width = size >> 16;
	*height = size & HARDWARE_SIZE_MAX;

	/* No picture. */
	if (size == 0U)
		return 0;

	/* Succeeded: a picture. */
	return 1;
}

/*
 * Tells whether a byte is a token character.
 */
static int
media_is_token_char(
	unsigned char byte)
{
	size_t index;

	/* Letters and digits are token characters. */
	if (byte >= (unsigned char)'a' && byte <= (unsigned char)'z')
		return 1;
	if (byte >= (unsigned char)'A' && byte <= (unsigned char)'Z')
		return 1;
	if (byte >= (unsigned char)'0' && byte <= (unsigned char)'9')
		return 1;

	/* Looks the byte up among the symbols; the table's own NUL is not a match. */
	for (index = 0U;
	     media_token_symbols[index] != '\0';
	     index++) {
		if ((unsigned char)media_token_symbols[index] == byte)
			return 1;
	}

	/* Not a token character. */
	return 0;
}

/*
 * Tells whether a byte is optional whitespace: a space or a horizontal tab.
 */
static int
media_is_ows(
	unsigned char byte)
{
	/* A space is whitespace. */
	if (byte == (unsigned char)' ')
		return 1;

	/* So is a horizontal tab. */
	if (byte == (unsigned char)'\t')
		return 1;

	/* Nothing else is. */
	return 0;
}

/*
 * Reads a hexadecimal digit of either case; -1 for any other byte.
 */
static int
media_hex_value(
	unsigned char byte)
{
	/* A decimal digit is its own value. */
	if (byte >= (unsigned char)'0' && byte <= (unsigned char)'9')
		return (int)byte - (int)'0';

	/* A lower-case letter a to f is 10 to 15. */
	if (byte >= (unsigned char)'a' && byte <= (unsigned char)'f')
		return (int)byte - (int)'a' + 10;

	/* An upper-case letter A to F is 10 to 15 too. */
	if (byte >= (unsigned char)'A' && byte <= (unsigned char)'F')
		return (int)byte - (int)'A' + 10;

	/* Not a hexadecimal digit. */
	return -1;
}

/*
 * Compares bytes with a lower-case name, ignoring ASCII case.
 *
 * The locale's case rules are not used: a type's case folds the ASCII way.
 */
static int
media_equals_nocase(
	const char *text,
	size_t length,
	const char *name)
{
	size_t index;
	unsigned char byte;

	/* Compares every byte, folding the text's upper-case letters. */
	for (index = 0U;
	     index < length;
	     index++) {
		byte = (unsigned char)text[index];
		if (byte >= (unsigned char)'A' && byte <= (unsigned char)'Z')
			byte = (unsigned char)(byte - (unsigned char)'A' + (unsigned char)'a');

		/* A name shorter than the text, or a different byte, is a difference. */
		if (name[index] == '\0')
			return 0;
		if ((unsigned char)name[index] != byte)
			return 0;
	}

	/* The name must end where the text does. */
	if (name[length] != '\0')
		return 0;

	/* Equal. */
	return 1;
}

/*
 * Compares bytes with a name exactly.
 */
static int
media_equals_exact(
	const char *text,
	size_t length,
	const char *name)
{
	size_t index;

	/* Compares every byte. */
	for (index = 0U;
	     index < length;
	     index++) {
		if (name[index] == '\0')
			return 0;
		if (name[index] != text[index])
			return 0;
	}

	/* The name must end where the text does. */
	if (name[length] != '\0')
		return 0;

	/* Equal. */
	return 1;
}

/*
 * Moves the cursor past spaces and horizontal tabs.
 */
static void
media_skip_ows(
	struct media_cursor *cursor)
{
	int ows;

	/* Steps over every optional whitespace byte. */
	while (cursor->position < cursor->length) {
		ows = media_is_ows((unsigned char)cursor->text[cursor->position]);
		if (ows == 0)
			break;
		cursor->position++;
	}
}

/*
 * Reads a token; reports where it starts and how long it is.
 *
 * Returns 1 for a token of at least one byte, 0 when none is there (the
 * cursor does not move then).
 */
static int
media_read_token(
	struct media_cursor *cursor,
	const char **start,
	size_t *length)
{
	size_t begin;
	int token_char;

	/* Takes the run of token characters. */
	begin = cursor->position;
	while (cursor->position < cursor->length) {
		token_char = media_is_token_char((unsigned char)cursor->text[cursor->position]);
		if (token_char == 0)
			break;
		cursor->position++;
	}

	/* Reports that no token is there. */
	if (cursor->position == begin)
		return 0;

	/* Reports where the token is. */
	*start = cursor->text + begin;
	*length = cursor->position - begin;

	/* Succeeded: a token was read. */
	return 1;
}

/*
 * Reads a quoted string, the cursor being at its opening quote.
 *
 * The content goes to out unescaped (a backslash takes the byte after it as
 * it is) when out is not NULL; its length goes to out_length.  Returns 1,
 * or 0 for a string that does not close or holds a byte a quoted string
 * cannot (RFC 9110 5.6.4).  out holds as many bytes as the text, which is
 * enough because no byte is stored without being read.
 */
static int
media_read_quoted(
	struct media_cursor *cursor,
	char *out,
	size_t *out_length)
{
	unsigned char byte;
	size_t stored;

	/* Steps over the opening quote. */
	cursor->position++;

	/* Reads the content up to the closing quote. */
	stored = 0U;
	while (cursor->position < cursor->length) {
		byte = (unsigned char)cursor->text[cursor->position];
		cursor->position++;

		/* The closing quote ends the string. */
		if (byte == (unsigned char)'"') {
			*out_length = stored;

			/* Succeeded: the string closed. */
			return 1;
		}

		/* A backslash makes the next byte a plain one. */
		if (byte == (unsigned char)'\\') {
			if (cursor->position >= cursor->length)
				return 0;
			byte = (unsigned char)cursor->text[cursor->position];
			cursor->position++;
		}

		/* Refuses a control byte; a tab, a space, a visible byte and a byte above 0x7f are the content. */
		if (byte != (unsigned char)'\t' && byte < 0x20U)
			return 0;
		if (byte == 0x7fU)
			return 0;

		/* Keeps the byte. */
		if (out != NULL)
			out[stored] = (char)byte;
		stored++;
	}

	/* The text ended before the closing quote. */
	return 0;
}

/*
 * Reads the MIME type and its parameters.
 *
 * Reports the container and the first codecs parameter.  Every parameter is
 * checked for its form, but only the first codecs is kept.  Returns 1, or 0
 * for a text that is not a media type.
 */
static int
media_parse(
	const char *text,
	size_t length,
	unsigned *container,
	struct media_codecs *codecs)
{
	struct media_cursor cursor;
	const char *type;
	size_t type_length;
	const char *subtype;
	size_t subtype_length;
	const char *name;
	size_t name_length;
	const char *value;
	size_t value_length;
	size_t stored;
	size_t index;
	char *keep;
	int is_codecs;
	int read;

	cursor.text = text;
	cursor.length = length;
	cursor.position = 0U;

	/* Reads the type, a slash and the subtype, with whitespace around the whole. */
	media_skip_ows(&cursor);
	read = media_read_token(&cursor, &type, &type_length);
	if (read == 0)
		return 0;
	if (cursor.position >= cursor.length)
		return 0;
	if (cursor.text[cursor.position] != '/')
		return 0;
	cursor.position++;
	read = media_read_token(&cursor, &subtype, &subtype_length);
	if (read == 0)
		return 0;
	*container = media_container_of(type, type_length, subtype, subtype_length);
	media_skip_ows(&cursor);

	/* Reads the parameters, each after a semicolon. */
	while (cursor.position < cursor.length) {
		if (cursor.text[cursor.position] != ';')
			return 0;
		cursor.position++;
		media_skip_ows(&cursor);

		/* A semicolon that ends the text leaves no parameter, which is accepted. */
		if (cursor.position >= cursor.length)
			break;

		/* Reads the name and the equals sign, with no whitespace around the sign. */
		read = media_read_token(&cursor, &name, &name_length);
		if (read == 0)
			return 0;
		if (cursor.position >= cursor.length)
			return 0;
		if (cursor.text[cursor.position] != '=')
			return 0;
		cursor.position++;
		if (cursor.position >= cursor.length)
			return 0;

		/* Only the first codecs parameter is kept. */
		is_codecs = 0;
		if (codecs->seen == 0)
			is_codecs = media_equals_nocase(name, name_length, "codecs");

		/* Reads the value, a quoted string or a token; the codecs value is kept, any other is only checked. */
		keep = NULL;
		if (is_codecs != 0)
			keep = codecs->text;
		if (cursor.text[cursor.position] == '"') {
			read = media_read_quoted(&cursor, keep, &stored);
			if (read == 0)
				return 0;
		} else {
			read = media_read_token(&cursor, &value, &value_length);
			if (read == 0)
				return 0;
			stored = value_length;

			/* Copies a token value that is the codecs. */
			if (is_codecs != 0) {
				for (index = 0U;
				     index < value_length;
				     index++)
					codecs->text[index] = value[index];
			}
		}

		/* Remembers the codecs value. */
		if (is_codecs != 0) {
			codecs->length = stored;
			codecs->seen = 1;
		}

		/* A parameter ends at whitespace, a semicolon or the end of the text. */
		media_skip_ows(&cursor);
	}

	/* Succeeded: the text is a media type. */
	return 1;
}

/*
 * Names the container of a MIME type.
 */
static unsigned
media_container_of(
	const char *type,
	size_t type_length,
	const char *subtype,
	size_t subtype_length)
{
	int is_video;
	int is_audio;
	int same;

	/* Takes the major type. */
	is_video = media_equals_nocase(type, type_length, "video");
	is_audio = media_equals_nocase(type, type_length, "audio");

	/* Names the containers of a video type. */
	if (is_video != 0) {
		same = media_equals_nocase(subtype, subtype_length, "mp4");
		if (same != 0)
			return CONTAINER_VIDEO_MP4;
		same = media_equals_nocase(subtype, subtype_length, "x-matroska");
		if (same != 0)
			return CONTAINER_VIDEO_MKV;
		same = media_equals_nocase(subtype, subtype_length, "webm");
		if (same != 0)
			return CONTAINER_VIDEO_WEBM;
	}

	/* Names the containers of an audio type. */
	if (is_audio != 0) {
		same = media_equals_nocase(subtype, subtype_length, "mp4");
		if (same != 0)
			return CONTAINER_AUDIO_MP4;
		same = media_equals_nocase(subtype, subtype_length, "x-m4a");
		if (same != 0)
			return CONTAINER_AUDIO_M4A;
		same = media_equals_nocase(subtype, subtype_length, "wav");
		if (same != 0)
			return CONTAINER_AUDIO_WAV;
		same = media_equals_nocase(subtype, subtype_length, "x-wav");
		if (same != 0)
			return CONTAINER_AUDIO_WAV;

		/* WAVE's other registered names. */
		same = media_equals_nocase(subtype, subtype_length, "wave");
		if (same != 0)
			return CONTAINER_AUDIO_WAV;

		/* The vendor's name of WAVE. */
		same = media_equals_nocase(subtype, subtype_length, "vnd.wave");
		if (same != 0)
			return CONTAINER_AUDIO_WAV;

		/* MPEG audio, which is MP3 here. */
		same = media_equals_nocase(subtype, subtype_length, "mpeg");
		if (same != 0)
			return CONTAINER_AUDIO_MPEG;

		/* MP3's common name. */
		same = media_equals_nocase(subtype, subtype_length, "mp3");
		if (same != 0)
			return CONTAINER_AUDIO_MPEG;

		/* And its older one. */
		same = media_equals_nocase(subtype, subtype_length, "x-mp3");
		if (same != 0)
			return CONTAINER_AUDIO_MPEG;

		/* FLAC. */
		same = media_equals_nocase(subtype, subtype_length, "flac");
		if (same != 0)
			return CONTAINER_AUDIO_FLAC;

		/* FLAC's older name. */
		same = media_equals_nocase(subtype, subtype_length, "x-flac");
		if (same != 0)
			return CONTAINER_AUDIO_FLAC;

		/* Ogg. */
		same = media_equals_nocase(subtype, subtype_length, "ogg");
		if (same != 0)
			return CONTAINER_AUDIO_OGG;
		same = media_equals_nocase(subtype, subtype_length, "webm");
		if (same != 0)
			return CONTAINER_AUDIO_WEBM;
	}

	/* Any other MIME type is not taken. */
	return CONTAINER_NONE;
}

/*
 * Judges one codecs item (already trimmed and not empty).
 *
 * Reports ITEM_OK, ITEM_AMBIGUOUS or ITEM_NO and, except for NO, the kind
 * the codec is.  The four-letter codes are case sensitive; hexadecimal
 * digits are not.
 */
static unsigned
media_classify_item(
	const char *item,
	size_t length,
	unsigned *kind)
{
	const char *rest;
	size_t rest_length;
	size_t index;
	int digit;
	int all_hex;
	int is_avc;
	int same;
	unsigned profile;
	unsigned level;

	/* Judges the H.264 forms, avc1 and avc3. */
	is_avc = 0;
	if (length >= 4U) {
		is_avc = media_equals_exact(item, 4U, "avc1");
		if (is_avc == 0)
			is_avc = media_equals_exact(item, 4U, "avc3");
	}
	if (is_avc != 0) {
		*kind = MEDIA_TYPE_VIDEO;

		/* The bare code names H.264 and no profile, which is ambiguous. */
		if (length == 4U)
			return ITEM_AMBIGUOUS;

		/* A fifth byte that is not a dot is another code that begins alike. */
		if (item[4] != '.')
			return ITEM_NO;

		/* Takes what follows the dot. */
		rest = item + 5;
		rest_length = length - 5U;

		/* Any form but six hexadecimal digits is ambiguous. */
		all_hex = 0;
		if (rest_length == 6U) {
			all_hex = 1;
			for (index = 0U;
			     index < 6U;
			     index++) {
				digit = media_hex_value((unsigned char)rest[index]);
				if (digit < 0)
					all_hex = 0;
			}
		}
		if (all_hex == 0)
			return ITEM_AMBIGUOUS;

		/* Takes the profile (the first two digits) and the level (the last two); the constraint flags are not read. */
		profile = (unsigned)media_hex_value((unsigned char)rest[0]) * 16U + (unsigned)media_hex_value((unsigned char)rest[1]);
		level = (unsigned)media_hex_value((unsigned char)rest[4]) * 16U + (unsigned)media_hex_value((unsigned char)rest[5]);

		/* Takes the profiles the decoders have. */
		if (profile != AVC_PROFILE_BASELINE && profile != AVC_PROFILE_MAIN && profile != AVC_PROFILE_HIGH)
			return ITEM_NO;

		/* Refuses a level above the highest decoded. */
		if (level > AVC_LEVEL_MAX)
			return ITEM_NO;

		/* Succeeded: a profile and level the decoders have. */
		return ITEM_OK;
	}

	/* Judges AAC: the low complexity forms are decoded. */
	same = media_equals_exact(item, length, "mp4a.40.2");
	if (same == 0)
		same = media_equals_exact(item, length, "mp4a.40.02");
	if (same == 0)
		same = media_equals_exact(item, length, "mp4a.67");
	if (same != 0) {
		*kind = MEDIA_TYPE_AUDIO;

		/* Succeeded: AAC-LC. */
		return ITEM_OK;
	}

	/* The bare AAC object type 0x40 names AAC and no profile, which is ambiguous. */
	same = media_equals_exact(item, length, "mp4a.40");
	if (same != 0) {
		*kind = MEDIA_TYPE_AUDIO;
		return ITEM_AMBIGUOUS;
	}

	/* Every other codec is not decoded. */
	return ITEM_NO;
}

/*
 * Judges a container with the codecs a type names.
 *
 * Reports MEDIA_TYPE_NO, MAYBE or PROBABLY as the question of canPlayType
 * has it, and in kinds the kinds the type names (with MEDIA_TYPE_WEBM for a
 * WebM container); kinds is untouched for NO.  *opus is set to 1 when an
 * item of the list is Opus.
 *
 * Of the Ogg and WebM containers Opus sound is decoded, and in video/webm
 * VP9 pictures while vp9 is 1; every other codec is refused there.
 * video/webm with no codecs is refused while vp9 is 0, since a WebM video is
 * normally VP8 or VP9.
 */
static unsigned
media_judge(
	unsigned container,
	const struct media_codecs *codecs,
	int vp9,
	unsigned *kinds,
	int *opus)
{
	unsigned allowed;
	unsigned major;
	unsigned sum;
	unsigned kind;
	unsigned item_answer;
	unsigned count;
	int ambiguous;
	int ows;
	int same;
	int is_opus;
	int is_vp9;
	int webm;
	int opus_only;
	size_t item_start;
	size_t item_end;
	size_t position;
	size_t trim_start;
	size_t trim_end;

	/* Takes the kinds the container holds and the kind its major type names. */
	allowed = MEDIA_TYPE_AUDIO;
	major = MEDIA_TYPE_AUDIO;
	if (container == CONTAINER_VIDEO_MP4 || container == CONTAINER_VIDEO_MKV) {
		allowed = MEDIA_TYPE_VIDEO | MEDIA_TYPE_AUDIO;
		major = MEDIA_TYPE_VIDEO;
	}

	/* A WebM video holds sound and picture as a video container does. */
	webm = container == CONTAINER_AUDIO_WEBM || container == CONTAINER_VIDEO_WEBM;
	if (container == CONTAINER_VIDEO_WEBM) {
		allowed = MEDIA_TYPE_VIDEO | MEDIA_TYPE_AUDIO;
		major = MEDIA_TYPE_VIDEO;
	}
	opus_only = webm || container == CONTAINER_AUDIO_OGG;

	/* Refuses a MIME type that is not a container. */
	if (container == CONTAINER_NONE)
		return MEDIA_TYPE_NO;

	/* A type with no codecs is a maybe: the container is known and what is in it is not.  MPEG audio's and FLAC's types name their codec. */
	if (codecs->length == 0U) {
		if (container == CONTAINER_VIDEO_WEBM && vp9 == 0)
			return MEDIA_TYPE_NO;
		*kinds = major;
		if (webm)
			*kinds |= MEDIA_TYPE_WEBM;

		/* MPEG audio's and FLAC's types name their one codec. */
		if (container == CONTAINER_AUDIO_MPEG || container == CONTAINER_AUDIO_FLAC)
			return MEDIA_TYPE_PROBABLY;

		/* Otherwise the codecs decide. */
		return MEDIA_TYPE_MAYBE;
	}

	/* Judges every item of the list, which is split at the commas. */
	sum = 0U;
	count = 0U;
	ambiguous = 0;
	item_start = 0U;
	for (position = 0U;
	     position <= codecs->length;
	     position++) {
		/* An item ends at a comma or at the end of the list. */
		if (position < codecs->length && codecs->text[position] != ',')
			continue;
		item_end = position;

		/* Refuses a list with more items than are read. */
		count++;
		if (count > MEDIA_TYPE_CODECS_MAX)
			return MEDIA_TYPE_NO;

		/* Drops the whitespace around the item. */
		trim_start = item_start;
		trim_end = item_end;
		while (trim_start < trim_end) {
			ows = media_is_ows((unsigned char)codecs->text[trim_start]);
			if (ows == 0)
				break;
			trim_start++;
		}
		while (trim_end > trim_start) {
			ows = media_is_ows((unsigned char)codecs->text[trim_end - 1U]);
			if (ows == 0)
				break;
			trim_end--;
		}

		/* Refuses an empty item: ",," or a trailing comma. */
		if (trim_start == trim_end)
			return MEDIA_TYPE_NO;

		/* Judges the item: a WAVE file's one codec is its format tag 1, uncompressed sound; MPEG audio's is mp3; FLAC's is flac. */
		kind = 0U;
		if (container == CONTAINER_AUDIO_WAV) {
			same = media_equals_exact(codecs->text + trim_start, trim_end - trim_start, "1");
			if (same == 0)
				return MEDIA_TYPE_NO;

			/* The one codec of a WAVE file. */
			kind = MEDIA_TYPE_AUDIO;
			item_answer = ITEM_OK;
		} else if (container == CONTAINER_AUDIO_MPEG) {
			same = media_equals_exact(codecs->text + trim_start, trim_end - trim_start, "mp3");
			if (same == 0)
				return MEDIA_TYPE_NO;

			/* The one codec of MPEG audio. */
			kind = MEDIA_TYPE_AUDIO;
			item_answer = ITEM_OK;
		} else if (container == CONTAINER_AUDIO_FLAC) {
			same = media_equals_exact(codecs->text + trim_start, trim_end - trim_start, "flac");
			if (same == 0)
				return MEDIA_TYPE_NO;

			/* The one codec of FLAC. */
			kind = MEDIA_TYPE_AUDIO;
			item_answer = ITEM_OK;
		} else {
			/* Opus and, in video/webm, VP9 are judged by themselves; any other code by the common rules, which Ogg and WebM do not take. */
			is_opus = media_is_opus(codecs->text + trim_start, trim_end - trim_start, container);
			is_vp9 = 0;
			if (container == CONTAINER_VIDEO_WEBM && vp9 != 0)
				is_vp9 = media_is_vp9(codecs->text + trim_start, trim_end - trim_start);
			if (is_opus != 0) {
				*opus = 1;
				kind = MEDIA_TYPE_AUDIO;
				item_answer = ITEM_OK;
			} else if (is_vp9 != 0) {
				kind = MEDIA_TYPE_VIDEO;
				item_answer = ITEM_OK;
			} else if (opus_only) {
				return MEDIA_TYPE_NO;
			} else {
				item_answer = media_classify_item(codecs->text + trim_start, trim_end - trim_start, &kind);
			}
		}
		if (item_answer == ITEM_NO)
			return MEDIA_TYPE_NO;

		/* Refuses a codec the container does not hold (video in an audio container). */
		if ((kind & ~allowed) != 0U)
			return MEDIA_TYPE_NO;

		/* Takes the item's kind, and remembers a form that is not certain. */
		sum |= kind;
		if (item_answer == ITEM_AMBIGUOUS)
			ambiguous = 1;

		/* The next item begins after the comma. */
		item_start = position + 1U;
	}

	/* Publishes the kinds of the items. */
	*kinds = sum;
	if (webm)
		*kinds |= MEDIA_TYPE_WEBM;

	/* An uncertain form makes the whole a maybe. */
	if (ambiguous != 0)
		return MEDIA_TYPE_MAYBE;

	/* Succeeded: every item is decoded. */
	return MEDIA_TYPE_PROBABLY;
}

/*
 * Tells whether a codecs item names Opus in a container that carries it:
 * "opus" in Ogg, WebM, Matroska and MP4, and in MP4 also "Opus", the name
 * of its sample entry.
 */
static int
media_is_opus(
	const char *item,
	size_t length,
	unsigned container)
{
	int mp4;
	int same;

	/* The containers that carry Opus. */
	mp4 = container == CONTAINER_VIDEO_MP4 || container == CONTAINER_AUDIO_MP4;
	if (!mp4 &&
	    container != CONTAINER_VIDEO_MKV &&
	    container != CONTAINER_AUDIO_OGG &&
	    container != CONTAINER_AUDIO_WEBM &&
	    container != CONTAINER_VIDEO_WEBM)
		return 0;

	/* The name every container uses. */
	same = media_equals_exact(item, length, "opus");
	if (same != 0)
		return 1;

	/* The name of MP4's sample entry. */
	if (mp4)
		return media_equals_exact(item, length, "Opus");

	/* Not Opus. */
	return 0;
}

/*
 * Tells whether a codecs item names VP9 that is decoded: "vp9" or "vp9.0",
 * or the long form "vp09.PP.LL.DD" with up to five more fields, each two
 * decimal digits: profile 0, a level up to 5.1, 8 bits, chroma 4:2:0 (00 or
 * 01), not the transfer of HDR (16 and 18) and not the RGB matrix (00); the
 * primaries and the range are only read.
 */
static int
media_is_vp9(
	const char *item,
	size_t length)
{
	static const unsigned levels[] = { 10U, 11U, 20U, 21U, 30U, 31U, 40U, 41U, 50U, 51U };
	size_t fields;
	size_t field;
	size_t level;
	const char *part;
	unsigned value;
	int same;
	int listed;

	/* The short names. */
	same = media_equals_exact(item, length, "vp9");
	if (same == 0)
		same = media_equals_exact(item, length, "vp9.0");
	if (same != 0)
		return 1;

	/* The long form: "vp09" and whole fields of three bytes. */
	if (length < 4U || (length - 4U) % 3U != 0U)
		return 0;
	same = media_equals_exact(item, 4U, "vp09");
	if (same == 0)
		return 0;
	fields = (length - 4U) / 3U;
	if (fields < VP9_FIELDS_MIN || fields > VP9_FIELDS_MAX)
		return 0;

	/* Every field is a dot and two digits, and takes its own values. */
	for (field = 0U; field < fields; field++) {
		part = item + 4U + field * 3U;
		if (part[0] != '.' || part[1] < '0' || part[1] > '9' || part[2] < '0' || part[2] > '9')
			return 0;
		value = (unsigned)(part[1] - '0') * 10U + (unsigned)(part[2] - '0');
		switch (field) {
		case 0U:
			/* The profile. */
			if (value != 0U)
				return 0;
			break;
		case 1U:
			/* The level. */
			listed = 0;
			for (level = 0U; level < sizeof(levels) / sizeof(levels[0]); level++) {
				if (levels[level] == value)
					listed = 1;
			}
			if (listed == 0)
				return 0;
			break;
		case 2U:
			/* The bit depth. */
			if (value != 8U)
				return 0;
			break;
		case 3U:
			/* The chroma subsampling. */
			if (value > 1U)
				return 0;
			break;
		case 5U:
			/* The transfer characteristics. */
			if (value == 16U || value == 18U)
				return 0;
			break;
		case 6U:
			/* The matrix coefficients. */
			if (value == 0U)
				return 0;
			break;
		default:
			/* The primaries and the range. */
			break;
		}
	}

	/* Succeeded: VP9 of a kind that is decoded. */
	return 1;
}
