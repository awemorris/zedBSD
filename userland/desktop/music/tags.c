/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tags of a song's file.  Its first bytes tell its kind: a WAVE file
 * has no tags read here, only its length and its sound, as mediafile reads
 * them; a FLAC file ("fLaC", also after ID3v2 tags) has its length and
 * sound read that way and its tags by tags-flac.c; an MP3 (an ID3v2 tag, or
 * the sync of a frame) has its length and sound read that way and its tags by
 * tags-id3.c; anything else is taken for an MP4 (m4a), whose movie box says
 * what the song is.
 *
 * The MP4's top-level boxes are walked with pread to find the movie
 * box (moov), which is read whole; in it, the movie header (mvhd)
 * gives the length, each track's handler (trak/mdia/hdlr) says
 * whether it is sound or pictures, and the iTunes-style list
 * (udta/meta/ilst) gives the title (the item ©nam), the artist
 * (©ART), the album's artist (aART), the album (©alb), the number on
 * the album (trkn) and the cover (covr).  Each item holds its value
 * in a data box: four bytes of version and type, four of locale, then
 * the value.
 */

#include "tags-private.h"

#include "userland/desktop/mediafile/mediafile.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The largest movie box read (a cover is in it). */
#define TAGS_MOOV_MAX		(64U * 1024U * 1024U)

/* The size of an ID3v2 tag's header, and the most tags passed over to find a FLAC stream. */
#define TAGS_ID3_HEADER		10U
#define TAGS_ID3_MAX		16U

/* The size of a box's header, and of one with a 64-bit size. */
#define TAGS_HEADER		8U
#define TAGS_HEADER_LARGE	16U

/* The four-character codes of the boxes and items read. */
#define TAGS_MOOV		0x6d6f6f76U	/* "moov" */
#define TAGS_MVHD		0x6d766864U	/* "mvhd" */
#define TAGS_TRAK		0x7472616bU	/* "trak" */
#define TAGS_MDIA		0x6d646961U	/* "mdia" */
#define TAGS_HDLR		0x68646c72U	/* "hdlr" */
#define TAGS_UDTA		0x75647461U	/* "udta" */
#define TAGS_META		0x6d657461U	/* "meta" */
#define TAGS_ILST		0x696c7374U	/* "ilst" */
#define TAGS_DATA		0x64617461U	/* "data" */
#define TAGS_SOUN		0x736f756eU	/* "soun": a track of sound */
#define TAGS_VIDE		0x76696465U	/* "vide": a track of pictures */
#define TAGS_NAME		0xa96e616dU	/* "\251nam": the title */
#define TAGS_ARTIST		0xa9415254U	/* "\251ART": the artist */
#define TAGS_ALBUM_ARTIST	0x61415254U	/* "aART": the album's artist */
#define TAGS_ALBUM		0xa9616c62U	/* "\251alb": the album */
#define TAGS_TRACK		0x74726b6eU	/* "trkn": the number on the album */
#define TAGS_COVER		0x636f7672U	/* "covr": the cover */

/* The size of a data box's type and locale, before its value. */
#define TAGS_DATA_HEAD		8U

/* One box found in a buffer: its type and its payload (after the header). */
struct tags_box {
	uint32_t type;
	const unsigned char *payload;
	size_t size;
};

static int tags_is_wave(const unsigned char *head);
static int tags_find_flac(int fd, uint64_t *begin);
static int tags_read_flac(const char *path, int fd, uint64_t begin, struct mu_tags *tags);
static int tags_is_mp3(const unsigned char *head);
static int tags_read_mp3(const char *path, int fd, struct mu_tags *tags);
static int tags_read_mp4(int fd, struct mu_tags *tags);
static int tags_read_moov(int fd, unsigned char **moov, size_t *size);
static int tags_next(const unsigned char *data, size_t size, size_t *offset, struct tags_box *box);
static int tags_child(const unsigned char *data, size_t size, uint32_t type, struct tags_box *box);
static void tags_movie_header(const struct tags_box *box, struct mu_tags *tags);
static void tags_track(const struct tags_box *box, struct mu_tags *tags);
static void tags_meta(const struct tags_box *box, struct mu_tags *tags);
static void tags_item(const struct tags_box *item, struct mu_tags *tags);
static uint32_t tags_be32(const unsigned char *bytes);
static uint64_t tags_be64(const unsigned char *bytes);

/*
 * Reads the tags of a file.  Returns 0 (tags holds what the file says;
 * what it does not say is empty, 0 or NULL), or an errno value: the file's
 * own, EINVAL for one that is neither a WAVE, FLAC or MP3 file mediafile
 * reads nor an MP4 with a movie box, EFBIG for a movie box larger than read,
 * ENOMEM.
 */
int
mu_tags_read(
	const char *path,
	struct mu_tags *tags)
{
	unsigned char head[TAGS_HEAD_SIZE];
	ssize_t got;
	uint64_t begin;
	int wave;
	int flac;
	int mp3;
	int error;
	int fd;

	/* Nothing known yet. */
	memset(tags, 0, sizeof(*tags));

	/* The first bytes tell the kind: WAVE (no tags), FLAC, MP3, or else MP4. */
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno;

	/* Reads the first bytes. */
	got = pread(fd, head, sizeof(head), 0);
	wave = 0;
	mp3 = 0;
	if (got == (ssize_t)sizeof(head)) {
		wave = tags_is_wave(head);
		mp3 = tags_is_mp3(head);
	}

	/* A WAVE file is read with mediafile alone. */
	if (wave) {
		(void)close(fd);
		error = mu_tags_sound(path, tags);
		if (error != 0)
			return error;

		/* Succeeded: a WAVE file has no tags to read. */
		return 0;
	}

	/* Looks for FLAC, past any ID3 tags. */
	flac = tags_find_flac(fd, &begin);
	if (flac)
		error = tags_read_flac(path, fd, begin, tags);
	else if (mp3)
		error = tags_read_mp3(path, fd, tags);
	else
		error = tags_read_mp4(fd, tags);

	/* The file is read; a failure to read it is the answer. */
	(void)close(fd);
	if (error != 0)
		return error;

	/* Succeeded: the file's tags are read. */
	return 0;
}

/*
 * Reads a sound file's length and whether it has sound (and pictures), with
 * mediafile.  Returns 0, or the errno value media_file_open gave.
 */
int
mu_tags_sound(
	const char *path,
	struct mu_tags *tags)
{
	const struct media_track *track;
	struct media_file *file;
	unsigned count;
	unsigned index;
	int error;

	/* The file, as the player reads it. */
	error = media_file_open(path, &file);
	if (error != 0)
		return error;

	/* Its tracks: sound and pictures. */
	count = media_file_track_count(file);
	for (index = 0; index < count; index++) {
		track = media_file_track(file, index);
		if (track == NULL)
			continue;

		/* A file with sound is a song. */
		if (track->kind == MEDIA_TRACK_AUDIO)
			tags->has_sound = 1;
		else if (track->kind == MEDIA_TRACK_VIDEO)
			tags->has_video = 1;
	}

	/* The length, in milliseconds. */
	tags->duration_ms = media_file_duration_us(file) / 1000;
	media_file_close(file);

	/* Succeeded: the file's sound is known. */
	return 0;
}

/*
 * Copies a UTF-8 value into a text field of MU_TEXT_MAX bytes: as much as
 * fits, not cutting a character, and stopping at a NUL or a control character.
 */
void
mu_tags_text(
	const unsigned char *value,
	size_t size,
	char *text)
{
	size_t length;

	/* The bytes up to the end, a NUL or a control character, within the field. */
	length = 0;
	while (length < size &&
	       length < MU_TEXT_MAX - 1U &&
	       value[length] >= 0x20U &&
	       value[length] != 0x7fU)
		length++;

	/* Not ending inside a character: the continuation bytes of a cut character go. */
	if (length < size && length == MU_TEXT_MAX - 1U) {
		while (length > 0U && (value[length] & 0xc0U) == 0x80U)
			length--;
	}

	/* The text. */
	memcpy(text, value, length);
	text[length] = '\0';
}

/*
 * Frees the cover the tags hold.
 */
void
mu_tags_release(
	struct mu_tags *tags)
{
	/* The cover's bytes. */
	free(tags->cover);
	tags->cover = NULL;
	tags->cover_size = 0;
}

/* Tells whether a file's first bytes are a WAVE file's: RIFF, a size, then WAVE. */
static int
tags_is_wave(
	const unsigned char *head)
{
	int riff;
	int wave;

	/* The container's name and the form's. */
	riff = memcmp(head, "RIFF", 4);
	wave = memcmp(head + 8, "WAVE", 4);

	/* Another container, or another form. */
	if (riff != 0)
		return 0;

	/* Another form is not WAVE. */
	if (wave != 0)
		return 0;

	/* Succeeded: a WAVE file. */
	return 1;
}

/* Tells whether a file is FLAC: "fLaC" at its start or after the ID3v2 tags there, its place in begin. */
static int
tags_find_flac(
	int fd,
	uint64_t *begin)
{
	unsigned char header[TAGS_ID3_HEADER];
	uint64_t at;
	uint64_t length;
	unsigned count;
	ssize_t got;
	int compared;

	/* Past each ID3v2 tag at the start: "ID3", a version, flags and a size of four 7-bit bytes. */
	at = 0U;
	for (count = 0U; count < TAGS_ID3_MAX; count++) {
		got = pread(fd, header, sizeof(header), (off_t)at);
		if (got != (ssize_t)sizeof(header))
			break;

		/* A tag starts with "ID3"; anything else is the stream. */
		compared = memcmp(header, "ID3", 3);
		if (compared != 0 || ((header[6] | header[7] | header[8] | header[9]) & 0x80U) != 0U)
			break;

		/* The tag's whole size, with its footer when there is one. */
		length = TAGS_ID3_HEADER + (((uint64_t)header[6] << 21) | ((uint64_t)header[7] << 14) |
					    ((uint64_t)header[8] << 7) | header[9]);
		if ((header[5] & 0x10U) != 0U)
			length += TAGS_ID3_HEADER;

		/* The next tag or the stream follows. */
		at += length;
	}

	/* The marker there. */
	got = pread(fd, header, 4U, (off_t)at);
	if (got != 4)
		return 0;

	/* Another stream is not FLAC. */
	compared = memcmp(header, "fLaC", 4);
	if (compared != 0)
		return 0;

	/* Succeeded: a FLAC file. */
	*begin = at;
	return 1;
}

/*
 * Reads a FLAC file: its length and sound with mediafile, then its comments
 * and picture.  A file the player cannot read is no song.  Returns 0 or an
 * errno value.
 */
static int
tags_read_flac(
	const char *path,
	int fd,
	uint64_t begin,
	struct mu_tags *tags)
{
	struct stat status;
	int error;

	/* The sound, then the file's size for the blocks. */
	error = mu_tags_sound(path, tags);
	if (error != 0)
		return error;

	/* The file's size. */
	error = fstat(fd, &status);
	if (error != 0)
		return errno;

	/* What the blocks say. */
	error = mu_tags_flac(fd, begin, (uint64_t)status.st_size, tags);
	if (error != 0)
		return error;

	/* Succeeded: the song's tags are read. */
	return 0;
}

/* Tells whether a file's first bytes are an MP3's: an ID3v2 tag, or a frame's eleven sync bits. */
static int
tags_is_mp3(
	const unsigned char *head)
{
	int tag;

	/* The tag's name, or the sync. */
	tag = memcmp(head, "ID3", 3);
	if (tag == 0)
		return 1;

	/* The first byte of the sync, then its three bits of the second. */
	if (head[0] != 0xffU)
		return 0;

	/* The second byte's sync bits. */
	if ((head[1] & 0xe0U) != 0xe0U)
		return 0;

	/* Succeeded: a frame's sync. */
	return 1;
}

/*
 * Reads an MP3 file: its length and sound as the player reads it, then its
 * tags.  A file the player cannot read is no song.  Returns 0 or an errno
 * value.
 */
static int
tags_read_mp3(
	const char *path,
	int fd,
	struct mu_tags *tags)
{
	struct stat status;
	int error;

	/* The sound, then the file's size for the tags at its end. */
	error = mu_tags_sound(path, tags);
	if (error != 0)
		return error;

	/* The file's size. */
	error = fstat(fd, &status);
	if (error != 0)
		return errno;

	/* What the tags say. */
	error = mu_tags_id3(fd, (uint64_t)status.st_size, tags);
	if (error != 0)
		return error;

	/* Succeeded: the song's tags are read. */
	return 0;
}

/* Reads the movie box of an MP4 and its tags into tags; 0 or an errno value. */
static int
tags_read_mp4(
	int fd,
	struct mu_tags *tags)
{
	struct tags_box box;
	unsigned char *moov;
	size_t moov_size;
	size_t offset;
	int found;
	int error;

	/* The movie box. */
	error = tags_read_moov(fd, &moov, &moov_size);
	if (error != 0)
		return error;

	/* Its boxes: the header, the tracks and the user data. */
	offset = 0;
	for (;;) {
		found = tags_next(moov, moov_size, &offset, &box);
		if (!found)
			break;
		if (box.type == TAGS_MVHD)
			tags_movie_header(&box, tags);
		else if (box.type == TAGS_TRAK)
			tags_track(&box, tags);
		else if (box.type == TAGS_UDTA)
			tags_meta(&box, tags);
	}

	/* Succeeded: the box is not needed after. */
	free(moov);
	return 0;
}

/* Finds the file's top-level movie box and reads its payload; 0 or an errno value. */
static int
tags_read_moov(
	int fd,
	unsigned char **moov,
	size_t *size)
{
	unsigned char header[TAGS_HEADER_LARGE];
	struct stat status;
	uint64_t offset;
	uint64_t length;
	uint32_t type;
	size_t header_size;
	ssize_t got;
	int error;

	/* The file's size bounds the walk. */
	*moov = NULL;
	*size = 0;
	error = fstat(fd, &status);
	if (error != 0)
		return errno;

	/* Each top-level box, by its header. */
	offset = 0;
	while (offset + TAGS_HEADER <= (uint64_t)status.st_size) {
		/* The header: the size and the type, and a 64-bit size when the size is 1. */
		got = pread(fd, header, sizeof(header), (off_t)offset);
		if (got < (ssize_t)TAGS_HEADER)
			return EINVAL;
		length = tags_be32(header);
		type = tags_be32(header + 4);
		header_size = TAGS_HEADER;
		if (length == 1U) {
			if (got < (ssize_t)TAGS_HEADER_LARGE)
				return EINVAL;
			length = tags_be64(header + 8);
			header_size = TAGS_HEADER_LARGE;
		}

		/* A size of 0 reaches the end of the file. */
		if (length == 0U)
			length = (uint64_t)status.st_size - offset;

		/* A box smaller than its header, or past the end, ends the walk. */
		if (length < header_size || length > (uint64_t)status.st_size - offset)
			return EINVAL;

		/* Not the movie box: the next one. */
		if (type != TAGS_MOOV) {
			offset += length;
			continue;
		}

		/* The movie box's payload, whole. */
		if (length - header_size > TAGS_MOOV_MAX)
			return EFBIG;
		*size = (size_t)(length - header_size);
		*moov = malloc(*size + 1U);
		if (*moov == NULL)
			return ENOMEM;
		got = pread(fd, *moov, *size, (off_t)(offset + header_size));
		if (got != (ssize_t)*size) {
			free(*moov);
			*moov = NULL;
			return EINVAL;
		}

		/* Succeeded: the box is read. */
		return 0;
	}

	/* No movie box. */
	return EINVAL;
}

/*
 * Finds the box at an offset in a buffer and moves the offset past it.
 * Returns 1 for a box, 0 at the end or at a box that does not fit.
 */
static int
tags_next(
	const unsigned char *data,
	size_t size,
	size_t *offset,
	struct tags_box *box)
{
	uint64_t length;
	size_t header_size;
	size_t left;

	/* A header's room. */
	if (*offset > size)
		return 0;
	left = size - *offset;
	if (left < TAGS_HEADER)
		return 0;

	/* The size and the type; a 64-bit size when the size is 1. */
	length = tags_be32(data + *offset);
	box->type = tags_be32(data + *offset + 4);
	header_size = TAGS_HEADER;
	if (length == 1U) {
		if (left < TAGS_HEADER_LARGE)
			return 0;
		length = tags_be64(data + *offset + 8);
		header_size = TAGS_HEADER_LARGE;
	}

	/* A size of 0 reaches the end of the buffer. */
	if (length == 0U)
		length = left;

	/* The box within the buffer. */
	if (length < header_size || length > left)
		return 0;

	/* Found: its payload, and the offset past it. */
	box->payload = data + *offset + header_size;
	box->size = (size_t)length - header_size;
	*offset += (size_t)length;
	return 1;
}

/* Finds the first box of a type among the boxes of a buffer; 1 when found. */
static int
tags_child(
	const unsigned char *data,
	size_t size,
	uint32_t type,
	struct tags_box *box)
{
	size_t offset;
	int found;

	/* Each box, until the type. */
	offset = 0;
	for (;;) {
		found = tags_next(data, size, &offset, box);
		if (!found)
			return 0;
		if (box->type == type)
			return 1;
	}
}

/* Reads the length from the movie header: its time scale and duration (32 or 64 bits by its version). */
static void
tags_movie_header(
	const struct tags_box *box,
	struct mu_tags *tags)
{
	uint64_t duration;
	uint32_t scale;

	/* Version 1: 64-bit times, the scale at 20 and the duration at 24. */
	if (box->size >= 32U && box->payload[0] == 1U) {
		scale = tags_be32(box->payload + 20);
		duration = tags_be64(box->payload + 24);
	} else if (box->size >= 20U) {
		/* Version 0: 32-bit times, the scale at 12 and the duration at 16. */
		scale = tags_be32(box->payload + 12);
		duration = tags_be32(box->payload + 16);
	} else {
		return;
	}

	/* The length in milliseconds. */
	if (scale == 0U)
		return;
	tags->duration_ms = (int64_t)(duration / scale * 1000U + duration % scale * 1000U / scale);
}

/* Notes the kind of a track from its media's handler: sound or pictures. */
static void
tags_track(
	const struct tags_box *box,
	struct mu_tags *tags)
{
	struct tags_box media;
	struct tags_box handler;
	uint32_t kind;
	int found;

	/* The media box, then its handler. */
	found = tags_child(box->payload, box->size, TAGS_MDIA, &media);
	if (!found)
		return;
	found = tags_child(media.payload, media.size, TAGS_HDLR, &handler);
	if (!found || handler.size < 12U)
		return;

	/* The handler's type: after the version, the flags and four bytes of pre-definition. */
	kind = tags_be32(handler.payload + 8);
	if (kind == TAGS_SOUN)
		tags->has_sound = 1;
	else if (kind == TAGS_VIDE)
		tags->has_video = 1;
}

/* Reads the items of the user data's metadata list. */
static void
tags_meta(
	const struct tags_box *box,
	struct mu_tags *tags)
{
	struct tags_box meta;
	struct tags_box list;
	struct tags_box item;
	const unsigned char *children;
	size_t children_size;
	size_t offset;
	uint32_t version;
	int found;

	/* The metadata box. */
	found = tags_child(box->payload, box->size, TAGS_META, &meta);
	if (!found)
		return;

	/* A full box (four bytes of version and flags, all zero) before its boxes, or QuickTime's without them. */
	children = meta.payload;
	children_size = meta.size;
	version = 1;
	if (meta.size >= 4U)
		version = tags_be32(meta.payload);
	if (version == 0U) {
		children = meta.payload + 4;
		children_size = meta.size - 4U;
	}

	/* The list of items. */
	found = tags_child(children, children_size, TAGS_ILST, &list);
	if (!found)
		return;

	/* Each item. */
	offset = 0;
	for (;;) {
		found = tags_next(list.payload, list.size, &offset, &item);
		if (!found)
			break;
		tags_item(&item, tags);
	}
}

/* Reads one item of the list: its first data box's value, into the field the item's type names. */
static void
tags_item(
	const struct tags_box *item,
	struct mu_tags *tags)
{
	struct tags_box data;
	const unsigned char *value;
	size_t size;
	int found;

	/* The data box, and its value after the type and the locale. */
	found = tags_child(item->payload, item->size, TAGS_DATA, &data);
	if (!found || data.size < TAGS_DATA_HEAD)
		return;

	/* The value and its length. */
	value = data.payload + TAGS_DATA_HEAD;
	size = data.size - TAGS_DATA_HEAD;

	/* The field. */
	switch (item->type) {
	case TAGS_NAME:
		mu_tags_text(value, size, tags->title);
		break;
	case TAGS_ARTIST:
		mu_tags_text(value, size, tags->artist);
		break;
	case TAGS_ALBUM_ARTIST:
		mu_tags_text(value, size, tags->album_artist);
		break;
	case TAGS_ALBUM:
		mu_tags_text(value, size, tags->album);
		break;
	case TAGS_TRACK:
		/* Two bytes of padding, the number, the count of the album's tracks. */
		if (size >= 4U)
			tags->track = (int)((unsigned)value[2] << 8 | (unsigned)value[3]);
		break;
	case TAGS_COVER:
		/* The first picture, when there is none yet (has_cover tells there is one, for a reader that does not keep it). */
		if (tags->cover != NULL || size == 0U || size > MU_COVER_MAX)
			break;
		tags->has_cover = 1;
		tags->cover = malloc(size);
		if (tags->cover == NULL)
			break;
		memcpy(tags->cover, value, size);
		tags->cover_size = size;
		break;
	default:
		break;
	}
}

/* Reads a big-endian 32-bit number. */
static uint32_t
tags_be32(
	const unsigned char *bytes)
{
	uint32_t number;

	/* The most significant byte first. */
	number = (uint32_t)bytes[0] << 24;
	number |= (uint32_t)bytes[1] << 16;
	number |= (uint32_t)bytes[2] << 8;
	number |= (uint32_t)bytes[3];
	return number;
}

/* Reads a big-endian 64-bit number. */
static uint64_t
tags_be64(
	const unsigned char *bytes)
{
	uint64_t number;

	/* The high half, then the low half. */
	number = (uint64_t)tags_be32(bytes) << 32;
	number |= (uint64_t)tags_be32(bytes + 4);
	return number;
}
