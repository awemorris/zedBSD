/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tags of a FLAC file (RFC 9639 8.6 and 8.8): the metadata blocks after
 * "fLaC" are walked, the Vorbis comments give the title (TITLE), the artist
 * (ARTIST), the album's artist (ALBUMARTIST or ALBUM ARTIST), the album
 * (ALBUM) and the number on the album (TRACKNUMBER), and the picture blocks
 * the cover.  A damaged or cut block is read as far as it goes.
 */

#include "tags-private.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

/* The size of the marker and of a metadata block's header. */
#define FLAC_MARKER		4U
#define FLAC_BLOCK_HEADER	4U

/* The kinds of block read. */
#define FLAC_VORBIS_COMMENT	4U
#define FLAC_PICTURE		6U

/* The most blocks walked, and the most of a comment block read. */
#define FLAC_BLOCKS_MAX		256U
#define FLAC_COMMENT_MAX	(1024U * 1024U)

/* The picture type of the front cover. */
#define FLAC_FRONT_COVER	3U

static int flac_comment_block(int fd, uint64_t at, size_t length, struct mu_tags *tags);
static void flac_comments(const unsigned char *data, size_t size, struct mu_tags *tags);
static void flac_comment(const unsigned char *comment, size_t length, struct mu_tags *tags);
static void flac_number(const unsigned char *value, size_t size, int *number);
static int flac_picture(int fd, uint64_t at, uint64_t length, int *front_taken, struct mu_tags *tags);
static int flac_read(int fd, uint64_t at, void *data, size_t size);
static uint32_t flac_be32(const unsigned char *bytes);
static uint32_t flac_le32(const unsigned char *bytes);

/*
 * Reads a FLAC file's comments and picture into tags, from the "fLaC" at
 * begin, in a file of size bytes.  Returns 0 or ENOMEM.
 */
int
mu_tags_flac(
	int fd,
	uint64_t begin,
	uint64_t size,
	struct mu_tags *tags)
{
	unsigned char header[FLAC_BLOCK_HEADER];
	uint64_t at;
	uint64_t length;
	uint64_t held;
	unsigned count;
	unsigned type;
	int commented;
	int front;
	int got;
	int error;

	/* Each block after the marker, until the last or the file's end. */
	at = begin + FLAC_MARKER;
	commented = 0;
	front = 0;
	for (count = 0U; count < FLAC_BLOCKS_MAX; count++) {
		if (at > size || size - at < FLAC_BLOCK_HEADER)
			break;

		/* Reads the block's header. */
		got = flac_read(fd, at, header, sizeof(header));
		if (!got)
			break;

		/* Its kind and length. */
		type = header[0] & 0x7fU;
		length = ((uint64_t)header[1] << 16) | ((uint64_t)header[2] << 8) | header[3];
		at += sizeof(header);

		/* A cut block is read as far as the file goes. */
		held = length;
		if (held > size - at)
			held = size - at;

		/* The first comment block, and the pictures. */
		error = 0;
		if (type == FLAC_VORBIS_COMMENT && !commented) {
			commented = 1;
			if (held > FLAC_COMMENT_MAX)
				held = FLAC_COMMENT_MAX;

			/* Takes its comments. */
			error = flac_comment_block(fd, at, (size_t)held, tags);
		} else if (type == FLAC_PICTURE) {
			error = flac_picture(fd, at, held, &front, tags);
		}

		/* A failure stops the walk. */
		if (error != 0)
			return error;

		/* The next block. */
		if ((header[0] & 0x80U) != 0U)
			break;

		/* The next block follows the whole of this one. */
		at += length;
	}

	/* Succeeded: what the blocks say is read. */
	return 0;
}

/* Reads a comment block of length bytes and takes its comments; 0 or ENOMEM. */
static int
flac_comment_block(
	int fd,
	uint64_t at,
	size_t length,
	struct mu_tags *tags)
{
	unsigned char *data;
	int got;

	/* The block's bytes. */
	if (length == 0U)
		return 0;

	/* Room for the block. */
	data = malloc(length);
	if (data == NULL)
		return ENOMEM;

	/* Reads it. */
	got = flac_read(fd, at, data, length);
	if (got)
		flac_comments(data, length, tags);

	/* The block is done with. */
	free(data);

	/* Succeeded: the block is read. */
	return 0;
}

/* Walks the comments: the vendor's string, their number, then each with its length, all little-endian. */
static void
flac_comments(
	const unsigned char *data,
	size_t size,
	struct mu_tags *tags)
{
	uint32_t vendor;
	uint32_t count;
	uint32_t index;
	uint32_t length;
	size_t at;

	/* The vendor's string and the number of comments. */
	if (size < 4U)
		return;

	/* The vendor's string is passed over, when it fits. */
	vendor = flac_le32(data);
	if (vendor > size - 4U)
		return;

	/* The number of comments follows it. */
	at = 4U + (size_t)vendor;
	if (size - at < 4U)
		return;

	/* How many comments there are. */
	count = flac_le32(data + at);
	at += 4U;

	/* Each comment that fits, no more than the bytes can hold. */
	for (index = 0U; index < count && size - at >= 4U; index++) {
		length = flac_le32(data + at);
		at += 4U;
		if (length > size - at)
			break;

		/* Takes it. */
		flac_comment(data + at, length, tags);
		at += length;
	}
}

/* Takes one comment, "NAME=value", into the field its name says; names are matched without case. */
static void
flac_comment(
	const unsigned char *comment,
	size_t length,
	struct mu_tags *tags)
{
	static const struct {
		const char *name;
		int field;
	} names[] = {
		{ "TITLE", 0 }, { "ARTIST", 1 }, { "ALBUMARTIST", 2 }, { "ALBUM ARTIST", 2 }, { "ALBUM", 3 },
		{ "TRACKNUMBER", 4 } };
	const unsigned char *equals;
	const unsigned char *value;
	char *fields[4];
	size_t name_length;
	size_t value_length;
	size_t index;
	size_t wanted;
	int compared;

	/* The name before the "=", the value after it. */
	equals = memchr(comment, '=', length);
	if (equals == NULL)
		return;

	/* The name's and the value's lengths. */
	name_length = (size_t)(equals - comment);
	value = equals + 1;
	value_length = length - name_length - 1U;

	/* The field the name says; a field already filled keeps the first value. */
	fields[0] = tags->title;
	fields[1] = tags->artist;
	fields[2] = tags->album_artist;
	fields[3] = tags->album;
	for (index = 0U; index < sizeof(names) / sizeof(names[0]); index++) {
		wanted = strlen(names[index].name);
		if (name_length != wanted)
			continue;

		/* The names are matched without case. */
		compared = strncasecmp((const char *)comment, names[index].name, wanted);
		if (compared != 0)
			continue;

		/* The number on the album is read as a number. */
		if (names[index].field == 4)
			flac_number(value, value_length, &tags->track);
		else
			mu_tags_utf8(value, value_length, fields[names[index].field]);

		/* The comment's name was found. */
		return;
	}
}

/* Reads the number at the start of a value ("3/12" is 3) into a number not yet known. */
static void
flac_number(
	const unsigned char *value,
	size_t size,
	int *number)
{
	size_t index;
	int read;

	/* The leading digits, within a sensible number. */
	if (*number != 0)
		return;

	/* Reads them. */
	read = 0;
	for (index = 0U; index < size && value[index] >= '0' && value[index] <= '9' && read < 100000; index++)
		read = read * 10 + (value[index] - '0');

	/* The number read, or 0. */
	*number = read;
}

/*
 * Takes a picture block of length bytes: its type, the media type, the
 * description, the size in pixels, then the picture, each length checked
 * against what is left.  Returns 0 or ENOMEM.
 */
static int
flac_picture(
	int fd,
	uint64_t at,
	uint64_t length,
	int *front_taken,
	struct mu_tags *tags)
{
	unsigned char head[8];
	unsigned char field[4];
	unsigned char *data;
	uint32_t type;
	uint32_t need;
	uint64_t left;
	int front;
	int got;

	/* The type and the media type's length. */
	if (length < sizeof(head))
		return 0;

	/* Reads them. */
	got = flac_read(fd, at, head, sizeof(head));
	if (!got)
		return 0;

	/* The picture's type and the media type's length. */
	type = flac_be32(head);
	need = flac_be32(head + 4);
	at += sizeof(head);
	left = length - sizeof(head);
	if (need > left)
		return 0;

	/* Passes the media type. */
	at += need;
	left -= need;

	/* The description. */
	if (left < sizeof(field))
		return 0;

	/* Reads the description's length. */
	got = flac_read(fd, at, field, sizeof(field));
	if (!got)
		return 0;

	/* How long it is. */
	need = flac_be32(field);
	at += sizeof(field);
	left -= sizeof(field);
	if (need > left)
		return 0;

	/* Passes the description. */
	at += need;
	left -= need;

	/* The width, height, depth and colours, then the picture's length. */
	if (left < 20U)
		return 0;

	/* Reads the picture's length after its size in pixels and colours. */
	got = flac_read(fd, at + 16U, field, sizeof(field));
	if (!got)
		return 0;

	/* How long the picture is. */
	need = flac_be32(field);
	at += 20U;
	left -= 20U;
	if (need == 0U ||
	    need > left ||
	    need > MU_COVER_MAX)
		return 0;

	/* The picture. */
	data = malloc(need);
	if (data == NULL)
		return ENOMEM;

	/* Whether it is the front cover. */
	front = 0;
	if (type == FLAC_FRONT_COVER)
		front = 1;

	/* Takes it when all of it is read. */
	got = flac_read(fd, at, data, need);
	if (got)
		mu_tags_picture(data, need, front, front_taken, tags);

	/* The block is done with. */
	free(data);

	/* Succeeded: the picture is taken. */
	return 0;
}

/* Reads exactly size bytes at a place; 1, or 0 when they are not there. */
static int
flac_read(
	int fd,
	uint64_t at,
	void *data,
	size_t size)
{
	ssize_t got;

	/* All of them or none. */
	got = pread(fd, data, size, (off_t)at);
	if (got != (ssize_t)size)
		return 0;

	/* Read. */
	return 1;
}

/* Reads a big-endian 32-bit number. */
static uint32_t
flac_be32(
	const unsigned char *bytes)
{
	/* The most significant byte first. */
	return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 | (uint32_t)bytes[2] << 8 | bytes[3];
}

/* Reads a little-endian 32-bit number. */
static uint32_t
flac_le32(
	const unsigned char *bytes)
{
	/* The least significant byte first. */
	return (uint32_t)bytes[3] << 24 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[1] << 8 | bytes[0];
}
