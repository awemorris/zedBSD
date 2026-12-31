/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tags of an MP3 file, from the public ID3 specifications (id3.org:
 * ID3v2.2.0, ID3v2.3.0 and ID3v2.4.0, and ID3v1).
 *
 * The ID3v2 tag at the start is read whole (up to 16 MiB of it) and its
 * frames walked one at a time: the title (TIT2, TT2), the artist (TPE1,
 * TP1), the album's artist (TPE2, TP2), the album (TALB, TAL), the number
 * on the album (TRCK, TRK) and the cover (APIC; an ID3v2.2 picture is not
 * read).  Compressed and encrypted frames are passed over;
 * unsynchronisation is undone.  Of a text frame with several values the
 * first is taken.
 *
 * What the ID3v2 tag does not say is taken from the ID3v1 tag at the
 * end.  A damaged or cut tag is read as far as it goes.
 */

#include "tags-private.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The most of an ID3v2 tag read, a cover included. */
#define ID3_MAX			(16U * 1024U * 1024U)

/* The size of the tag's header, and of an ID3v1 tag. */
#define ID3_HEADER		10U
#define ID3_V1_SIZE		128U

/* The flags of the tag's header. */
#define ID3_FLAG_UNSYNC		0x80U
#define ID3_FLAG_EXTENDED	0x40U	/* ID3v2.3 and 2.4; in 2.2 it says the tag is compressed */

/* The flags of an ID3v2.3 frame (its second byte). */
#define ID3_V23_COMPRESSED	0x80U
#define ID3_V23_ENCRYPTED	0x40U
#define ID3_V23_GROUPED		0x20U

/* The flags of an ID3v2.4 frame (its second byte). */
#define ID3_V24_GROUPED		0x40U
#define ID3_V24_COMPRESSED	0x08U
#define ID3_V24_ENCRYPTED	0x04U
#define ID3_V24_UNSYNC		0x02U
#define ID3_V24_LENGTH		0x01U

/* The text encodings. */
#define ID3_LATIN1		0U
#define ID3_UTF16		1U	/* with a byte order mark */
#define ID3_UTF16BE		2U
#define ID3_UTF8		3U

/* The picture type of the front cover. */
#define ID3_FRONT_COVER		3U

/* The character a damaged one becomes. */
#define ID3_REPLACEMENT		0xfffdU

/* The room of a text value converted to UTF-8, more than a field takes so that the field's copy sees it cut. */
#define ID3_TEXT_ROOM		(2U * MU_TEXT_MAX)

/*
 * One tag being read: its version, its header's flags, its bytes after the
 * header, and whether the cover taken is the front cover.
 */
struct id3_tag {
	unsigned version;
	unsigned flags;
	unsigned char *body;
	size_t size;
	int front;
};

static int id3_read_v2(int fd, uint64_t size, struct mu_tags *tags);
static void id3_frames(struct id3_tag *tag, struct mu_tags *tags);
static size_t id3_extended(const struct id3_tag *tag);
static size_t id3_frame_size(const struct id3_tag *tag, size_t at);
static int id3_frame_follows(const struct id3_tag *tag, size_t at);
static void id3_frame(struct id3_tag *tag, const unsigned char *id, unsigned flags, unsigned char *data, size_t size, struct mu_tags *tags);
static void id3_picture(struct id3_tag *tag, const unsigned char *data, size_t size, struct mu_tags *tags);
static int id3_picture_bytes(const unsigned char *data, size_t size);
static void id3_text_frame(const unsigned char *data, size_t size, char *field);
static void id3_number_frame(const unsigned char *data, size_t size, int *number);
static size_t id3_decode(unsigned encoding, const unsigned char *data, size_t size, unsigned char *out, size_t room);
static size_t id3_decode_utf16(unsigned encoding, const unsigned char *data, size_t size, unsigned char *out, size_t room);
static size_t id3_utf8_next(const unsigned char *data, size_t size, uint32_t *code);
static size_t id3_utf8_put(uint32_t code, unsigned char *out, size_t used, size_t room);
static size_t id3_terminated(unsigned encoding, const unsigned char *data, size_t size);
static size_t id3_unsynchronise(unsigned char *data, size_t size);
static int id3_read_v1(int fd, uint64_t size, struct mu_tags *tags);
static void id3_v1_field(const unsigned char *data, char *field);
static uint32_t id3_be32(const unsigned char *bytes);
static uint32_t id3_syncsafe(const unsigned char *bytes);

/*
 * Reads an MP3 file's tags into tags: the ID3v2 tag at its start, and for
 * what that does not say the ID3v1 tag at its end.  Damaged tags are read
 * as far as they go.  Returns 0 or ENOMEM.
 */
int
mu_tags_id3(
	int fd,
	uint64_t size,
	struct mu_tags *tags)
{
	int error;

	/* The tag at the start first: it says more. */
	error = id3_read_v2(fd, size, tags);
	if (error != 0)
		return error;

	/* Then the tag at the end, for what is still missing. */
	error = id3_read_v1(fd, size, tags);
	if (error != 0)
		return error;

	/* Succeeded: what the tags say is read. */
	return 0;
}

/*
 * Copies a UTF-8 value into a text field not yet filled, a damaged character
 * replaced by U+FFFD.
 */
void
mu_tags_utf8(
	const unsigned char *value,
	size_t size,
	char *field)
{
	unsigned char text[ID3_TEXT_ROOM];
	size_t length;

	/* The value checked, then fitted to the field. */
	if (field[0] != '\0')
		return;

	/* The value checked as UTF-8. */
	length = id3_decode(ID3_UTF8, value, size, text, sizeof(text));
	mu_tags_text(text, length, field);
}

/*
 * Keeps a picture as the album's cover: the first JPEG or PNG of a kept size,
 * which a front cover replaces when it is not one.
 */
void
mu_tags_picture(
	const unsigned char *data,
	size_t size,
	int front,
	int *front_taken,
	struct mu_tags *tags)
{
	unsigned char *copy;
	int image;

	/* A JPEG or PNG of a kept size. */
	if (size > MU_COVER_MAX)
		return;

	/* Looks at the bytes' signature. */
	image = id3_picture_bytes(data, size);
	if (!image)
		return;

	/* Kept unless one is already, except that the front cover wins over another. */
	if (tags->cover != NULL &&
	    (*front_taken || !front))
		return;

	/* The album has a cover, even if it cannot be copied. */
	tags->has_cover = 1;
	copy = malloc(size);
	if (copy == NULL)
		return;

	/* Keeps the copy in place of the one before. */
	memcpy(copy, data, size);
	free(tags->cover);
	tags->cover = copy;
	tags->cover_size = size;
	*front_taken = front;
}

/* Reads the ID3v2 tag at the start, when there is one; 0 or ENOMEM. */
static int
id3_read_v2(
	int fd,
	uint64_t size,
	struct mu_tags *tags)
{
	unsigned char header[ID3_HEADER];
	struct id3_tag tag;
	uint64_t length;
	ssize_t got;
	int compared;

	/* The header: "ID3", the version, the flags and a size of four 7-bit bytes. */
	got = pread(fd, header, sizeof(header), 0);
	if (got != (ssize_t)sizeof(header))
		return 0;

	/* A version from 2.2 to 2.4. */
	compared = memcmp(header, "ID3", 3);
	if (compared != 0 ||
	    header[3] < 2U ||
	    header[3] > 4U)
		return 0;

	/* The size bytes have no high bit. */
	if (((header[6] | header[7] | header[8] | header[9]) & 0x80U) != 0U)
		return 0;

	/* A compressed ID3v2.2 tag is not read. */
	memset(&tag, 0, sizeof(tag));
	tag.version = header[3];
	tag.flags = header[5];
	if (tag.version == 2U && (tag.flags & ID3_FLAG_EXTENDED) != 0U)
		return 0;

	/* As much of the tag as the file holds, and no more than read. */
	length = id3_syncsafe(header + 6);
	if (size < ID3_HEADER)
		return 0;

	/* No more than the file holds. */
	if (length > size - ID3_HEADER)
		length = size - ID3_HEADER;

	/* No more than is read at once. */
	if (length > ID3_MAX)
		length = ID3_MAX;

	/* An empty tag has no frames. */
	if (length == 0U)
		return 0;

	/* Room for the tag's bytes. */
	tag.body = malloc((size_t)length);
	if (tag.body == NULL)
		return ENOMEM;

	/* Reads them. */
	got = pread(fd, tag.body, (size_t)length, ID3_HEADER);
	if (got <= 0) {
		free(tag.body);
		return 0;
	}

	/* What was read is the tag. */
	tag.size = (size_t)got;

	/* Before ID3v2.4 the whole tag, the frames' headers too, is unsynchronised. */
	if (tag.version < 4U && (tag.flags & ID3_FLAG_UNSYNC) != 0U)
		tag.size = id3_unsynchronise(tag.body, tag.size);

	/* Each frame. */
	id3_frames(&tag, tags);
	free(tag.body);

	/* Succeeded: the tag is read. */
	return 0;
}

/* Walks the tag's frames until the padding, the end or a frame that does not fit. */
static void
id3_frames(
	struct id3_tag *tag,
	struct mu_tags *tags)
{
	size_t header;
	size_t at;
	size_t length;
	unsigned flags;

	/* The extended header comes before the frames. */
	at = id3_extended(tag);
	header = ID3_HEADER;
	if (tag->version == 2U)
		header = 6U;

	/* Each frame: its identifier, its size and (from 2.3) its flags. */
	while (at < tag->size && tag->size - at >= header) {
		/* Padding ends the frames. */
		if (tag->body[at] == 0U)
			break;

		/* Its size, within the tag. */
		length = id3_frame_size(tag, at);
		if (length > tag->size - at - header)
			break;

		/* ID3v2.2 has no frame flags. */
		flags = 0U;
		if (tag->version != 2U)
			flags = tag->body[at + 9U];

		/* Takes the frame's value and moves past it. */
		id3_frame(tag, tag->body + at, flags, tag->body + at + header, length, tags);
		at += header + length;
	}
}

/* Returns where the frames start: past the extended header, or the tag's end when that does not fit. */
static size_t
id3_extended(
	const struct id3_tag *tag)
{
	uint64_t length;

	/* Only ID3v2.3 and 2.4 have one. */
	if (tag->version == 2U || (tag->flags & ID3_FLAG_EXTENDED) == 0U)
		return 0U;

	/* Too little for its size field. */
	if (tag->size < 4U)
		return tag->size;

	/* 2.3 counts the bytes after its size; 2.4 counts itself too, in 7-bit bytes. */
	if (tag->version == 3U)
		length = (uint64_t)id3_be32(tag->body) + 4U;
	else
		length = id3_syncsafe(tag->body);

	/* One that runs past the tag leaves no frames. */
	if (length > tag->size)
		return tag->size;

	/* Succeeded: the frames follow. */
	return (size_t)length;
}

/*
 * Returns a frame's size.  ID3v2.4 writes it in 7-bit bytes, but some old
 * writers put a plain number there: the plain one is taken when the 7-bit
 * one does not lead to another frame and the plain one does.
 */
static size_t
id3_frame_size(
	const struct id3_tag *tag,
	size_t at)
{
	const unsigned char *bytes;
	uint32_t plain;
	uint32_t safe;
	int safe_follows;
	int plain_follows;

	/* ID3v2.2: three bytes. */
	bytes = tag->body + at;
	if (tag->version == 2U)
		return ((size_t)bytes[3] << 16) | ((size_t)bytes[4] << 8) | bytes[5];

	/* ID3v2.3: a plain number. */
	plain = id3_be32(bytes + 4);
	if (tag->version == 3U)
		return plain;

	/* ID3v2.4: 7-bit bytes, unless a high bit is set. */
	if (((bytes[4] | bytes[5] | bytes[6] | bytes[7]) & 0x80U) != 0U)
		return plain;

	/* Reads the size as ID3v2.4 writes it. */
	safe = id3_syncsafe(bytes + 4);
	if (safe == plain)
		return safe;

	/* The two differ: the one that leads to a frame. */
	safe_follows = id3_frame_follows(tag, at + ID3_HEADER + safe);
	plain_follows = id3_frame_follows(tag, at + ID3_HEADER + plain);
	if (!safe_follows && plain_follows)
		return plain;

	/* Otherwise the 7-bit size stands. */
	return safe;
}

/* Tells whether a frame, the padding or the tag's end is at a place. */
static int
id3_frame_follows(
	const struct id3_tag *tag,
	size_t at)
{
	unsigned char byte;
	unsigned i;

	/* The end of the tag, or the padding. */
	if (at == tag->size)
		return 1;

	/* Past the end nothing follows. */
	if (at > tag->size)
		return 0;

	/* The padding follows. */
	if (tag->body[at] == 0U)
		return 1;

	/* Too little for another identifier. */
	if (tag->size - at < 4U)
		return 0;

	/* A frame's identifier: capital letters and digits. */
	for (i = 0U; i < 4U; i++) {
		byte = tag->body[at + i];
		if ((byte < 'A' || byte > 'Z') &&
		    (byte < '0' || byte > '9'))
			return 0;
	}

	/* Succeeded: a frame follows. */
	return 1;
}

/* Reads one frame's data into the field it names; a field already filled keeps its first value. */
static void
id3_frame(
	struct id3_tag *tag,
	const unsigned char *id,
	unsigned flags,
	unsigned char *data,
	size_t size,
	struct mu_tags *tags)
{
	size_t skip;
	size_t width;
	int title;
	int artist;
	int album_artist;
	int album;
	int track;
	int picture;
	int compared;

	/* A compressed or encrypted frame is not read; the extra bytes of the other flags come before the data. */
	skip = 0U;
	if (tag->version == 3U) {
		if ((flags & (ID3_V23_COMPRESSED | ID3_V23_ENCRYPTED)) != 0U)
			return;

		/* A grouped frame has a byte before its data. */
		if ((flags & ID3_V23_GROUPED) != 0U)
			skip = 1U;
	} else if (tag->version == 4U) {
		if ((flags & (ID3_V24_COMPRESSED | ID3_V24_ENCRYPTED)) != 0U)
			return;

		/* An unsynchronised frame is undone. */
		if ((flags & ID3_V24_UNSYNC) != 0U || (tag->flags & ID3_FLAG_UNSYNC) != 0U)
			size = id3_unsynchronise(data, size);

		/* The group byte comes first. */
		if ((flags & ID3_V24_GROUPED) != 0U)
			skip = 1U;

		/* Then the four bytes of its length. */
		if ((flags & ID3_V24_LENGTH) != 0U)
			skip += 4U;
	}

	/* A frame shorter than what comes before its data. */
	if (skip > size)
		return;

	/* The data starts after it. */
	data += skip;
	size -= skip;

	/* The frame's kind, by its identifier in the version's form (ID3v2.2 has no picture read here). */
	width = 4U;
	if (tag->version == 2U) {
		width = 3U;

		/* The title. */
		title = 0;
		compared = memcmp(id, "TT2", width);
		if (compared == 0)
			title = 1;

		/* The artist. */
		artist = 0;
		compared = memcmp(id, "TP1", width);
		if (compared == 0)
			artist = 1;

		/* The album's artist. */
		album_artist = 0;
		compared = memcmp(id, "TP2", width);
		if (compared == 0)
			album_artist = 1;

		/* The album. */
		album = 0;
		compared = memcmp(id, "TAL", width);
		if (compared == 0)
			album = 1;

		/* The number on the album. */
		track = 0;
		compared = memcmp(id, "TRK", width);
		if (compared == 0)
			track = 1;

		/* No picture. */
		picture = 0;
	} else {
		/* The title. */
		title = 0;
		compared = memcmp(id, "TIT2", width);
		if (compared == 0)
			title = 1;

		/* The artist. */
		artist = 0;
		compared = memcmp(id, "TPE1", width);
		if (compared == 0)
			artist = 1;

		/* The album's artist. */
		album_artist = 0;
		compared = memcmp(id, "TPE2", width);
		if (compared == 0)
			album_artist = 1;

		/* The album. */
		album = 0;
		compared = memcmp(id, "TALB", width);
		if (compared == 0)
			album = 1;

		/* The number on the album. */
		track = 0;
		compared = memcmp(id, "TRCK", width);
		if (compared == 0)
			track = 1;

		/* The picture. */
		picture = 0;
		compared = memcmp(id, "APIC", width);
		if (compared == 0)
			picture = 1;
	}

	/* Its value. */
	if (title)
		id3_text_frame(data, size, tags->title);
	else if (artist)
		id3_text_frame(data, size, tags->artist);
	else if (album_artist)
		id3_text_frame(data, size, tags->album_artist);
	else if (album)
		id3_text_frame(data, size, tags->album);
	else if (track)
		id3_number_frame(data, size, &tags->track);
	else if (picture)
		id3_picture(tag, data, size, tags);
}

/* Takes an APIC frame's picture: the text encoding, the media type, the picture's type, a description and the bytes. */
static void
id3_picture(
	struct id3_tag *tag,
	const unsigned char *data,
	size_t size,
	struct mu_tags *tags)
{
	const unsigned char *end;
	unsigned encoding;
	unsigned type;
	size_t at;
	int front;

	/* The encoding and the media type, ended by a NUL. */
	if (size < 2U)
		return;

	/* The description's encoding, and the media type's end. */
	encoding = data[0];
	end = memchr(data + 1, 0, size - 1U);
	if (end == NULL)
		return;

	/* The type follows the media type. */
	at = (size_t)(end - data) + 1U;

	/* The picture's type and the description, ended by a NUL of the encoding. */
	if (at >= size)
		return;

	/* The picture's type. */
	type = data[at];
	at++;
	at += id3_terminated(encoding, data + at, size - at);
	if (at >= size)
		return;

	/* Whether it is the front cover. */
	front = 0;
	if (type == ID3_FRONT_COVER)
		front = 1;

	/* The bytes after them. */
	mu_tags_picture(data + at, size - at, front, &tag->front, tags);
}

/* Tells whether bytes start as a JPEG or a PNG does. */
static int
id3_picture_bytes(
	const unsigned char *data,
	size_t size)
{
	static const unsigned char png[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
	int compared;

	/* JPEG: the start-of-image marker and the start of another. */
	if (size >= 3U &&
	    data[0] == 0xffU &&
	    data[1] == 0xd8U &&
	    data[2] == 0xffU)
		return 1;

	/* PNG: its signature. */
	if (size < sizeof(png))
		return 0;

	/* The signature must match. */
	compared = memcmp(data, png, sizeof(png));
	if (compared != 0)
		return 0;

	/* Succeeded: a PNG. */
	return 1;
}

/* Reads a text frame (the encoding, then the values) into a field not yet filled. */
static void
id3_text_frame(
	const unsigned char *data,
	size_t size,
	char *field)
{
	unsigned char text[ID3_TEXT_ROOM];
	size_t length;

	/* The first value in UTF-8. */
	if (field[0] != '\0' || size < 1U)
		return;

	/* The first value converted. */
	length = id3_decode(data[0], data + 1, size - 1U, text, sizeof(text));
	mu_tags_text(text, length, field);
}

/* Reads the number at the start of a text frame ("3/12" is 3) into a number not yet known. */
static void
id3_number_frame(
	const unsigned char *data,
	size_t size,
	int *number)
{
	unsigned char text[ID3_TEXT_ROOM];
	size_t length;
	size_t i;
	int value;

	/* The first value's leading digits, within a sensible number. */
	if (*number != 0 || size < 1U)
		return;

	/* The first value converted. */
	length = id3_decode(data[0], data + 1, size - 1U, text, sizeof(text));
	value = 0;
	for (i = 0U; i < length && text[i] >= '0' && text[i] <= '9' && value < 100000; i++)
		value = value * 10 + (text[i] - '0');

	/* Keeps the number. */
	*number = value;
}

/* Converts the first value of an encoded text to UTF-8; returns the bytes made. */
static size_t
id3_decode(
	unsigned encoding,
	const unsigned char *data,
	size_t size,
	unsigned char *out,
	size_t room)
{
	uint32_t code;
	size_t used;
	size_t at;
	size_t step;

	/* UTF-16 is converted on its own. */
	if (encoding == ID3_UTF16 || encoding == ID3_UTF16BE) {
		used = id3_decode_utf16(encoding, data, size, out, room);
		return used;
	}

	/* Latin-1 is one byte a character; UTF-8 is checked, a damaged character replaced.  A NUL ends the value. */
	used = 0U;
	for (at = 0U; at < size && data[at] != 0U; at += step) {
		step = 1U;
		code = data[at];
		if (encoding != ID3_LATIN1)
			step = id3_utf8_next(data + at, size - at, &code);

		/* Adds the character. */
		used = id3_utf8_put(code, out, used, room);
	}

	/* Succeeded: the value is converted. */
	return used;
}

/* Converts a UTF-16 text (with a byte order mark, or big-endian) to UTF-8 up to its NUL. */
static size_t
id3_decode_utf16(
	unsigned encoding,
	const unsigned char *data,
	size_t size,
	unsigned char *out,
	size_t room)
{
	uint32_t code;
	uint32_t low;
	size_t used;
	size_t at;
	int big;

	/* The byte order: given, or said by a mark (little-endian without one). */
	big = 0;
	if (encoding == ID3_UTF16BE)
		big = 1;

	/* A mark at the start says the order and is passed over. */
	at = 0U;
	if (encoding == ID3_UTF16 && size >= 2U) {
		if (data[0] == 0xfeU && data[1] == 0xffU) {
			big = 1;
			at = 2U;
		} else if (data[0] == 0xffU && data[1] == 0xfeU) {
			at = 2U;
		}
	}

	/* Each code unit, and the pair of a character beyond the first plane. */
	used = 0U;
	while (at + 2U <= size) {
		/* The unit, by the byte order. */
		if (big)
			code = (uint32_t)data[at] << 8 | data[at + 1U];
		else
			code = (uint32_t)data[at + 1U] << 8 | data[at];

		/* A byte order mark is passed over. */
		at += 2U;

		/* A NUL ends the value. */
		if (code == 0U)
			break;

		/* A high half takes the low half after it. */
		if (code >= 0xd800U &&
		    code <= 0xdbffU &&
		    at + 2U <= size) {
			if (big)
				low = (uint32_t)data[at] << 8 | data[at + 1U];
			else
				low = (uint32_t)data[at + 1U] << 8 | data[at];

			/* Only a low half completes the pair. */
			if (low >= 0xdc00U && low <= 0xdfffU) {
				code = 0x10000U + ((code - 0xd800U) << 10) + (low - 0xdc00U);
				at += 2U;
			}
		}

		/* Half a pair on its own is damage. */
		if (code >= 0xd800U && code <= 0xdfffU)
			code = ID3_REPLACEMENT;

		/* Adds the character. */
		used = id3_utf8_put(code, out, used, room);
	}

	/* Succeeded: the value is converted. */
	return used;
}

/* Reads one UTF-8 character; returns the bytes it takes, a damaged one becoming U+FFFD of one byte. */
static size_t
id3_utf8_next(
	const unsigned char *data,
	size_t size,
	uint32_t *code)
{
	uint32_t value;
	uint32_t least;
	size_t length;
	size_t i;

	/* The lead byte says the length and the least value that needs it. */
	*code = data[0];
	if (data[0] < 0x80U)
		return 1U;

	/* A damaged character until the whole one is read. */
	*code = ID3_REPLACEMENT;
	if ((data[0] & 0xe0U) == 0xc0U) {
		length = 2U;
		least = 0x80U;
		value = data[0] & 0x1fU;
	} else if ((data[0] & 0xf0U) == 0xe0U) {
		length = 3U;
		least = 0x800U;
		value = data[0] & 0x0fU;
	} else if ((data[0] & 0xf8U) == 0xf0U) {
		length = 4U;
		least = 0x10000U;
		value = data[0] & 0x07U;
	} else {
		return 1U;
	}

	/* A character cut short is damage. */
	if (length > size)
		return 1U;

	/* The continuation bytes. */
	for (i = 1U; i < length; i++) {
		if ((data[i] & 0xc0U) != 0x80U)
			return 1U;

		/* Six bits of the continuation byte. */
		value = value << 6 | (data[i] & 0x3fU);
	}

	/* Too long a form, a surrogate or a value past the last character is damage. */
	if (value < least ||
	    value > 0x10ffffU ||
	    (value >= 0xd800U && value <= 0xdfffU))
		return 1U;

	/* The character. */
	*code = value;

	/* Succeeded: the bytes it takes. */
	return length;
}

/* Puts a character in UTF-8 when it fits whole; returns the bytes used. */
static size_t
id3_utf8_put(
	uint32_t code,
	unsigned char *out,
	size_t used,
	size_t room)
{
	unsigned char bytes[4];
	size_t length;

	/* One to four bytes. */
	if (code < 0x80U) {
		bytes[0] = (unsigned char)code;
		length = 1U;
	} else if (code < 0x800U) {
		bytes[0] = (unsigned char)(0xc0U | code >> 6);
		bytes[1] = (unsigned char)(0x80U | (code & 0x3fU));
		length = 2U;
	} else if (code < 0x10000U) {
		bytes[0] = (unsigned char)(0xe0U | code >> 12);
		bytes[1] = (unsigned char)(0x80U | ((code >> 6) & 0x3fU));
		bytes[2] = (unsigned char)(0x80U | (code & 0x3fU));
		length = 3U;
	} else {
		bytes[0] = (unsigned char)(0xf0U | code >> 18);
		bytes[1] = (unsigned char)(0x80U | ((code >> 12) & 0x3fU));
		bytes[2] = (unsigned char)(0x80U | ((code >> 6) & 0x3fU));
		bytes[3] = (unsigned char)(0x80U | (code & 0x3fU));
		length = 4U;
	}

	/* Whole or not at all. */
	if (length > room - used)
		return used;

	/* Copies it after what is there. */
	memcpy(out + used, bytes, length);

	/* Succeeded: the new length. */
	return used + length;
}

/* Returns the bytes of a text ended by a NUL of its encoding, the NUL included (all of them without one). */
static size_t
id3_terminated(
	unsigned encoding,
	const unsigned char *data,
	size_t size)
{
	size_t at;

	/* UTF-16 ends with a pair of zero bytes at an even place. */
	if (encoding == ID3_UTF16 || encoding == ID3_UTF16BE) {
		for (at = 0U; at + 2U <= size; at += 2U) {
			if (data[at] == 0U && data[at + 1U] == 0U)
				return at + 2U;
		}

		/* The whole text without a NUL. */
		return size;
	}

	/* The others end with one zero byte. */
	for (at = 0U; at < size; at++) {
		if (data[at] == 0U)
			return at + 1U;
	}

	/* The whole text without a NUL. */
	return size;
}

/* Undoes unsynchronisation in place (FF 00 is FF); returns the new size. */
static size_t
id3_unsynchronise(
	unsigned char *data,
	size_t size)
{
	size_t from;
	size_t to;

	/* Each byte, the zero put after an FF left out. */
	to = 0U;
	for (from = 0U; from < size; from++) {
		data[to] = data[from];
		to++;
		if (data[from] == 0xffU &&
		    from + 1U < size &&
		    data[from + 1U] == 0U)
			from++;
	}

	/* The new size. */
	return to;
}

/* Fills the fields still empty from the ID3v1 tag at the end, when there is one; 0. */
static int
id3_read_v1(
	int fd,
	uint64_t size,
	struct mu_tags *tags)
{
	unsigned char tag[ID3_V1_SIZE];
	ssize_t got;
	int compared;

	/* The last 128 bytes, beginning "TAG". */
	if (size < ID3_V1_SIZE)
		return 0;

	/* Reads the last bytes. */
	got = pread(fd, tag, sizeof(tag), (off_t)(size - ID3_V1_SIZE));
	if (got != (ssize_t)sizeof(tag))
		return 0;

	/* An ID3v1 tag begins with "TAG". */
	compared = memcmp(tag, "TAG", 3);
	if (compared != 0)
		return 0;

	/* The title, the artist and the album, 30 bytes each. */
	id3_v1_field(tag + 3, tags->title);
	id3_v1_field(tag + 33, tags->artist);
	id3_v1_field(tag + 63, tags->album);

	/* ID3v1.1: a zero before the comment's last byte makes that byte the number on the album. */
	if (tags->track == 0 &&
	    tag[125] == 0U &&
	    tag[126] != 0U)
		tags->track = tag[126];

	/* Succeeded: the tag is read. */
	return 0;
}

/* Reads a 30-byte Latin-1 field, its padding left out, into a field not yet filled. */
static void
id3_v1_field(
	const unsigned char *data,
	char *field)
{
	unsigned char text[ID3_TEXT_ROOM];
	size_t length;

	/* A field already filled keeps its value. */
	if (field[0] != '\0')
		return;

	/* Up to a NUL, the trailing spaces left out. */
	length = 0U;
	while (length < 30U && data[length] != 0U)
		length++;

	/* Drops the padding spaces. */
	while (length > 0U && data[length - 1U] == ' ')
		length--;

	/* The field's text in UTF-8. */
	length = id3_decode(ID3_LATIN1, data, length, text, sizeof(text));
	mu_tags_text(text, length, field);
}

/* Reads a big-endian 32-bit number. */
static uint32_t
id3_be32(
	const unsigned char *bytes)
{
	uint32_t number;

	/* The most significant byte first. */
	number = (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16;
	number |= (uint32_t)bytes[2] << 8 | bytes[3];

	/* The number. */
	return number;
}

/* Reads a number of four 7-bit bytes, the high bits ignored. */
static uint32_t
id3_syncsafe(
	const unsigned char *bytes)
{
	uint32_t number;

	/* The most significant seven bits first. */
	number = (uint32_t)(bytes[0] & 0x7fU) << 21 | (uint32_t)(bytes[1] & 0x7fU) << 14;
	number |= (uint32_t)(bytes[2] & 0x7fU) << 7 | (bytes[3] & 0x7fU);

	/* The number. */
	return number;
}
