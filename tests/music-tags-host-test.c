/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks what Music makes of MP3 and FLAC files' tags
 * (tests/music-tags-host-test.sh makes the files in the folder named on the
 * command line): ffmpeg's ID3v2.3 and ID3v2.4 tags, an ID3v1 tag alone, tags
 * built here (ID3v2.2, the text encodings, the pictures, unsynchronisation,
 * extended headers, padding, old writers' plain sizes), damaged and cut tags;
 * ffmpeg's FLAC comments and picture, comments and pictures built here, and
 * damaged and cut blocks; and the collection's listing.
 */

#include "userland/desktop/music/music.h"
#include "userland/desktop/music/tags-private.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The most bytes of a built file. */
#define TEST_ROOM		(10U * 1024U * 1024U)

/* The one-byte changes tried. */
#define TEST_CHANGES		20000U

/* A run of bytes being built. */
struct test_bytes {
	unsigned char data[TEST_ROOM];
	size_t size;
};

/* The checks made and failed. */
static unsigned long test_checks;
static unsigned long test_failures;

/* The folder of the run, and the audio frames of a file without tags. */
static const char *test_folder;
static unsigned char *test_audio;
static size_t test_audio_size;

/* plain.flac's bytes: its STREAMINFO block's 34 bytes and its frames. */
static unsigned char *test_flac;
static const unsigned char *test_streaminfo;
static const unsigned char *test_frames;
static size_t test_frames_size;

/* Counts one check and tells a failed one. */
static void
expect(
	int passed,
	const char *what)
{
	test_checks++;
	if (passed)
		return;
	test_failures++;
	printf("FAIL: %s\n", what);
}

/* Compares a field with the text wanted. */
static void
expect_text(
	const char *is,
	const char *wanted,
	const char *what)
{
	test_checks++;
	if (strcmp(is, wanted) == 0)
		return;
	test_failures++;
	printf("FAIL: %s: '%s' for '%s'\n", what, is, wanted);
}

/* Reads a whole file of the folder. */
static unsigned char *
load(
	const char *name,
	size_t *size)
{
	char path[1024];
	unsigned char *bytes;
	FILE *input;
	long length;

	*size = 0U;
	snprintf(path, sizeof(path), "%s/%s", test_folder, name);
	input = fopen(path, "rb");
	if (input == NULL) {
		printf("cannot read %s\n", path);
		exit(2);
	}
	fseek(input, 0L, SEEK_END);
	length = ftell(input);
	rewind(input);
	bytes = malloc((size_t)length + 1U);
	if (bytes == NULL || fread(bytes, 1U, (size_t)length, input) != (size_t)length)
		exit(2);
	fclose(input);
	*size = (size_t)length;
	return bytes;
}

/* Adds bytes to a run. */
static void
put(
	struct test_bytes *run,
	const void *bytes,
	size_t size)
{
	if (size > sizeof(run->data) - run->size)
		exit(2);
	if (size != 0U)
		memcpy(run->data + run->size, bytes, size);
	run->size += size;
}

/* Adds a number of so many bytes, big-endian or in 7-bit bytes. */
static void
put_number(
	struct test_bytes *run,
	uint32_t value,
	unsigned bytes,
	int syncsafe)
{
	unsigned char byte;
	unsigned i;
	unsigned step;

	step = syncsafe ? 7U : 8U;
	for (i = 0U; i < bytes; i++) {
		byte = (unsigned char)(value >> (step * (bytes - 1U - i)));
		if (syncsafe)
			byte &= 0x7fU;
		put(run, &byte, 1U);
	}
}

/* Adds one frame of a version, with its flags and data. */
static void
frame(
	struct test_bytes *run,
	unsigned version,
	const char *id,
	unsigned flags,
	const void *data,
	size_t size)
{
	unsigned char pair[2];

	if (version == 2U) {
		put(run, id, 3U);
		put_number(run, (uint32_t)size, 3U, 0);
	} else {
		put(run, id, 4U);
		put_number(run, (uint32_t)size, 4U, version == 4U);
		pair[0] = 0U;
		pair[1] = (unsigned char)flags;
		put(run, pair, 2U);
	}
	put(run, data, size);
}

/* A text frame of an encoding. */
static void
text_frame(
	struct test_bytes *run,
	unsigned version,
	const char *id,
	unsigned encoding,
	const void *text,
	size_t size)
{
	unsigned char data[1024];

	data[0] = (unsigned char)encoding;
	memcpy(data + 1, text, size);
	frame(run, version, id, 0U, data, size + 1U);
}

/* An APIC frame of a picture type and the given bytes. */
static void
picture_frame(
	struct test_bytes *run,
	unsigned type,
	const void *bytes,
	size_t size)
{
	static struct test_bytes data;
	unsigned char byte;

	data.size = 0U;
	byte = 1U;
	put(&data, &byte, 1U);
	put(&data, "image/jpeg", 11U);
	byte = (unsigned char)type;
	put(&data, &byte, 1U);
	put(&data, "\xff\xfe" "c\0\0\0", 6U);
	put(&data, bytes, size);
	frame(run, 3U, "APIC", 0U, data.data, data.size);
}

/* Writes a file: the tag's header over the body, the audio, and an optional ID3v1 tag. */
static const char *
write_tagged(
	const char *name,
	unsigned version,
	unsigned flags,
	const struct test_bytes *body,
	const unsigned char *v1)
{
	static struct test_bytes file;
	static char path[1024];
	unsigned char head[6];
	FILE *output;

	file.size = 0U;
	if (version != 0U) {
		memcpy(head, "ID3", 3U);
		head[3] = (unsigned char)version;
		head[4] = 0U;
		head[5] = (unsigned char)flags;
		put(&file, head, 6U);
		put_number(&file, (uint32_t)body->size, 4U, 1);
		put(&file, body->data, body->size);
	}
	put(&file, test_audio, test_audio_size);
	if (v1 != NULL)
		put(&file, v1, 128U);
	snprintf(path, sizeof(path), "%s/%s", test_folder, name);
	output = fopen(path, "wb");
	if (output == NULL || fwrite(file.data, 1U, file.size, output) != file.size)
		exit(2);
	fclose(output);
	return path;
}

/* Reads a built file's tags, expecting it to be a song. */
static void
read_song(
	const char *path,
	struct mu_tags *tags,
	const char *what)
{
	int error;

	error = mu_tags_read(path, tags);
	expect(error == 0 && tags->has_sound && tags->duration_ms > 0, what);
}

/* The files ffmpeg tagged: ID3v2.3 and 2.4 with covers, and one without tags. */
static void
check_ffmpeg(
	void)
{
	static const char *const names[] = { "v23.mp3", "v24.mp3" };
	static const char *const covers[] = { "cover.png", "cover.jpg" };
	struct mu_tags tags;
	unsigned char *cover;
	size_t cover_size;
	char path[1024];
	unsigned i;

	for (i = 0U; i < 2U; i++) {
		snprintf(path, sizeof(path), "%s/%s", test_folder, names[i]);
		read_song(path, &tags, names[i]);
		expect_text(tags.title, "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81\xae\xe9\xa1\x8c \xc3\xa9 \xf0\xa0\xae\xb7", "title");
		expect_text(tags.artist, "\xe6\xad\x8c\xe6\x89\x8b \xc3\xa9", "artist");
		expect_text(tags.album_artist, "Ensemble", "album artist");
		expect_text(tags.album, "\xe3\x82\xa2\xe3\x83\xab\xe3\x83\x90\xe3\x83\xa0", "album");
		expect(tags.track == 3, "track 3 of 12");
		expect(tags.duration_ms >= 990 && tags.duration_ms <= 1010, "one second");
		cover = load(covers[i], &cover_size);
		expect(tags.has_cover && tags.cover_size == cover_size && tags.cover != NULL &&
		       memcmp(tags.cover, cover, cover_size) == 0, "the cover's bytes");
		free(cover);
		mu_tags_release(&tags);
	}

	snprintf(path, sizeof(path), "%s/plain.mp3", test_folder);
	read_song(path, &tags, "plain.mp3");
	expect(tags.title[0] == '\0' && tags.artist[0] == '\0' && tags.album[0] == '\0' && tags.track == 0 && !tags.has_cover,
	       "no tags, nothing said");
	mu_tags_release(&tags);
}

/* ID3v2.2 and the text encodings. */
static void
check_texts(
	void)
{
	static struct test_bytes body;
	struct mu_tags tags;
	const char *path;

	/* ID3v2.2: Latin-1 text, a picture left unread. */
	body.size = 0U;
	text_frame(&body, 2U, "TT2", 0U, "Caf\xe9", 4U);
	text_frame(&body, 2U, "TP1", 0U, "Two", 3U);
	text_frame(&body, 2U, "TP2", 0U, "Band", 4U);
	text_frame(&body, 2U, "TAL", 0U, "Disc", 4U);
	text_frame(&body, 2U, "TRK", 0U, "7", 1U);
	frame(&body, 2U, "PIC", 0U, "\0JPG\0x\0\xff\xd8\xff", 10U);
	path = write_tagged("v22.mp3", 2U, 0U, &body, NULL);
	read_song(path, &tags, "v22");
	expect_text(tags.title, "Caf\xc3\xa9", "v22 Latin-1 title");
	expect_text(tags.artist, "Two", "v22 artist");
	expect_text(tags.album_artist, "Band", "v22 album artist");
	expect_text(tags.album, "Disc", "v22 album");
	expect(tags.track == 7 && !tags.has_cover, "v22 track, no picture");
	mu_tags_release(&tags);

	/* UTF-16 with either mark and a pair, UTF-16BE, UTF-8, the first of several values. */
	body.size = 0U;
	text_frame(&body, 3U, "TIT2", 1U, "\xff\xfe\x42\xd8\xb7\xdf" "a\0\0\0\xff\xfe" "b\0", 14U);
	text_frame(&body, 3U, "TPE1", 1U, "\xfe\xff\0x\0y", 6U);
	text_frame(&body, 3U, "TPE2", 2U, "\x65\xe5\0\0\0z", 6U);
	text_frame(&body, 4U, "TALB", 3U, "\xe2\x99\xaa\0more", 8U);
	path = write_tagged("enc.mp3", 3U, 0U, &body, NULL);
	read_song(path, &tags, "encodings");
	expect_text(tags.title, "\xf0\xa0\xae\xb7" "a", "UTF-16LE with a surrogate pair, first value");
	expect_text(tags.artist, "xy", "UTF-16 with a big-endian mark");
	expect_text(tags.album_artist, "\xe6\x97\xa5", "UTF-16BE");
	expect_text(tags.album, "\xe2\x99\xaa", "UTF-8, first value");
	mu_tags_release(&tags);

	/* Damaged characters become U+FFFD. */
	body.size = 0U;
	text_frame(&body, 3U, "TIT2", 3U, "a\xff" "b\xc3", 4U);
	text_frame(&body, 3U, "TPE1", 1U, "\xff\xfe\x42\xd8" "c\0", 6U);
	text_frame(&body, 3U, "TALB", 3U, "\xed\xa0\x80" "d", 4U);
	path = write_tagged("broken-chars.mp3", 3U, 0U, &body, NULL);
	read_song(path, &tags, "damaged characters");
	expect_text(tags.title, "a\xef\xbf\xbd" "b\xef\xbf\xbd", "bad UTF-8");
	expect_text(tags.artist, "\xef\xbf\xbd" "c", "a lone surrogate");
	expect_text(tags.album, "\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd" "d", "a surrogate in UTF-8");
	mu_tags_release(&tags);
}

/* The pictures chosen. */
static void
check_pictures(
	void)
{
	static struct test_bytes body;
	static unsigned char large[MU_COVER_MAX + 1U];
	static const unsigned char jpeg[] = { 0xff, 0xd8, 0xff, 0xe0, 1, 2 };
	static const unsigned char png[] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a, 7 };
	struct mu_tags tags;
	const char *path;

	/* The front cover wins over an earlier picture. */
	body.size = 0U;
	picture_frame(&body, 0U, jpeg, sizeof(jpeg));
	picture_frame(&body, 3U, png, sizeof(png));
	picture_frame(&body, 3U, jpeg, sizeof(jpeg));
	path = write_tagged("front.mp3", 3U, 0U, &body, NULL);
	read_song(path, &tags, "front cover");
	expect(tags.cover_size == sizeof(png) && tags.cover != NULL && memcmp(tags.cover, png, sizeof(png)) == 0,
	       "the first front cover");
	mu_tags_release(&tags);

	/* Without a front cover, the first picture. */
	body.size = 0U;
	picture_frame(&body, 0U, png, sizeof(png));
	picture_frame(&body, 4U, jpeg, sizeof(jpeg));
	path = write_tagged("first.mp3", 3U, 0U, &body, NULL);
	read_song(path, &tags, "first picture");
	expect(tags.cover_size == sizeof(png) && tags.cover != NULL && memcmp(tags.cover, png, sizeof(png)) == 0,
	       "the first picture");
	mu_tags_release(&tags);

	/* Too large a picture and bytes of no picture are passed over. */
	body.size = 0U;
	memcpy(large, jpeg, sizeof(jpeg));
	picture_frame(&body, 3U, large, sizeof(large));
	picture_frame(&body, 3U, "GIF89a", 6U);
	path = write_tagged("large.mp3", 3U, 0U, &body, NULL);
	read_song(path, &tags, "a picture too large");
	expect(!tags.has_cover && tags.cover == NULL, "no cover kept");
	mu_tags_release(&tags);
}

/* Unsynchronisation, extended headers, padding, plain sizes and frames passed over. */
static void
check_forms(
	void)
{
	static struct test_bytes body;
	static struct test_bytes clean;
	struct mu_tags tags;
	const char *path;
	unsigned char data[256];
	unsigned char zero;
	size_t i;

	/* ID3v2.3: the whole tag unsynchronised, an extended header and padding. */
	clean.size = 0U;
	put_number(&clean, 6U, 4U, 0);
	put(&clean, "\0\0\0\0\0\4", 6U);
	text_frame(&clean, 3U, "TIT2", 0U, "A\xff\0Z", 4U);
	text_frame(&clean, 3U, "TALB", 0U, "\xff\xfbx", 3U);
	put(&clean, "\0\0\0\0", 4U);
	body.size = 0U;
	zero = 0U;
	for (i = 0U; i < clean.size; i++) {
		put(&body, &clean.data[i], 1U);
		if (clean.data[i] == 0xffU)
			put(&body, &zero, 1U);
	}
	path = write_tagged("unsync3.mp3", 3U, 0xc0U, &body, NULL);
	read_song(path, &tags, "v23 unsynchronised");
	expect_text(tags.title, "A\xc3\xbf", "v23 title, up to the NUL after ff");
	expect_text(tags.album, "\xc3\xbf\xc3\xbbx", "v23 album past the unsynchronisation");
	mu_tags_release(&tags);

	/* ID3v2.4: an extended header, a frame unsynchronised with its length, a grouped frame. */
	body.size = 0U;
	put_number(&body, 6U, 4U, 1);
	put(&body, "\1\0", 2U);
	memcpy(data, "\0\0\0\4" "\0q\xff\0\xe9", 9U);
	frame(&body, 4U, "TIT2", 0x03U, data, 9U);
	memcpy(data, "\7\0Grp", 5U);
	frame(&body, 4U, "TPE1", 0x40U, data, 5U);
	path = write_tagged("unsync4.mp3", 4U, 0x40U, &body, NULL);
	read_song(path, &tags, "v24 unsynchronised frame");
	expect_text(tags.title, "q\xc3\xbf\xc3\xa9", "v24 unsynchronised title");
	expect_text(tags.artist, "Grp", "v24 grouped artist");
	mu_tags_release(&tags);

	/* ID3v2.4 with a plain size, as some old writers put it: the next frame is still found. */
	body.size = 0U;
	data[0] = 0U;
	memset(data + 1, 't', 199U);
	put(&body, "TIT2", 4U);
	put_number(&body, 200U, 4U, 0);
	put(&body, "\0\0", 2U);
	put(&body, data, 200U);
	text_frame(&body, 4U, "TALB", 0U, "After", 5U);
	path = write_tagged("itunes.mp3", 4U, 0U, &body, NULL);
	read_song(path, &tags, "v24 plain size");
	expect(strlen(tags.title) == 199U && tags.title[198] == 't', "the long title");
	expect_text(tags.album, "After", "the frame after a plain size");
	mu_tags_release(&tags);

	/* Compressed and encrypted frames are passed over. */
	body.size = 0U;
	frame(&body, 3U, "TIT2", 0x80U, "\0\0\0\4\0zip", 8U);
	frame(&body, 3U, "TALB", 0x40U, "\1\0secret", 8U);
	text_frame(&body, 3U, "TPE1", 0U, "Plain", 5U);
	path = write_tagged("packed.mp3", 3U, 0U, &body, NULL);
	read_song(path, &tags, "packed frames");
	expect(tags.title[0] == '\0' && tags.album[0] == '\0', "packed frames are not read");
	expect_text(tags.artist, "Plain", "the frame after them");
	mu_tags_release(&tags);
}

/* ID3v1 fills what ID3v2 does not say. */
static void
check_v1(
	void)
{
	static struct test_bytes body;
	unsigned char v1[128];
	struct mu_tags tags;
	const char *path;

	memset(v1, 0, sizeof(v1));
	memcpy(v1, "TAG", 3U);
	memcpy(v1 + 3, "Ignored", 7U);
	memcpy(v1 + 33, "Name      ", 10U);
	memcpy(v1 + 63, "Am\xe9", 3U);
	v1[126] = 9U;
	body.size = 0U;
	text_frame(&body, 3U, "TIT2", 0U, "New", 3U);
	path = write_tagged("both.mp3", 3U, 0U, &body, v1);
	read_song(path, &tags, "v2 and v1");
	expect_text(tags.title, "New", "v2 title wins");
	expect_text(tags.artist, "Name", "v1 artist without its spaces");
	expect_text(tags.album, "Am\xc3\xa9", "v1 Latin-1 album");
	expect(tags.track == 9, "v1.1 track");
	mu_tags_release(&tags);

	/* An ID3v1 tag alone, a full 30-byte title among it. */
	memset(v1, 0, sizeof(v1));
	memcpy(v1, "TAG", 3U);
	memcpy(v1 + 3, "A title of thirty characters!!", 30U);
	memcpy(v1 + 33, "Old Artist", 10U);
	memcpy(v1 + 63, "Old Album", 9U);
	memcpy(v1 + 97, "a comment of thirty characters", 30U);
	path = write_tagged("v1only.mp3", 0U, 0U, &body, v1);
	read_song(path, &tags, "v1 alone");
	expect_text(tags.title, "A title of thirty characters!!", "v1 title");
	expect_text(tags.artist, "Old Artist", "v1 artist");
	expect_text(tags.album, "Old Album", "v1 album");
	expect(tags.track == 0, "no track with a full comment");
	expect(tags.album_artist[0] == '\0' && !tags.has_cover, "v1 has no more");
	mu_tags_release(&tags);
}

/* Lies and cuts: read as far as they go, never past the bytes. */
static void
check_damage(
	void)
{
	static struct test_bytes body;
	static struct test_bytes good;
	struct mu_tags tags;
	const char *path;
	unsigned char *bytes;
	unsigned char *copy;
	size_t size;
	size_t tag_size;
	size_t length;
	char changed[1024];
	FILE *output;
	unsigned n;
	int error;
	int fd;

	/* A frame that says it is larger than the tag: what came before is kept. */
	body.size = 0U;
	text_frame(&body, 3U, "TIT2", 0U, "Kept", 4U);
	put(&body, "TPE1", 4U);
	put_number(&body, 0x7fffffffU, 4U, 0);
	put(&body, "\0\0\0lost", 7U);
	path = write_tagged("huge-frame.mp3", 3U, 0U, &body, NULL);
	read_song(path, &tags, "a huge frame");
	expect_text(tags.title, "Kept", "the frame before a huge one");
	expect(tags.artist[0] == '\0', "the huge frame is not read");
	mu_tags_release(&tags);

	/* A tag that says it is larger than the file is not a song the player reads. */
	path = write_tagged("huge-tag.mp3", 3U, 0U, &body, NULL);
	fd = open(path, O_WRONLY);
	expect(fd >= 0 && pwrite(fd, "\x7f\x7f\x7f\x7f", 4U, 6) == 4, "write the size");
	close(fd);
	error = mu_tags_read(path, &tags);
	expect(error != 0, "a tag larger than the file");
	mu_tags_release(&tags);

	/* A whole good tag for the cuts and changes. */
	good.size = 0U;
	text_frame(&good, 3U, "TIT2", 1U, "\xff\xfe\x42\xd8\xb7\xdf", 6U);
	text_frame(&good, 4U, "TPE1", 3U, "\xe2\x99\xaa", 3U);
	text_frame(&good, 3U, "TALB", 0U, "Album", 5U);
	text_frame(&good, 3U, "TRCK", 0U, "3/12", 4U);
	picture_frame(&good, 3U, "\xff\xd8\xff\xe0" "0123456789", 14U);
	path = write_tagged("good.mp3", 3U, 0U, &good, NULL);
	read_song(path, &tags, "the good tag");
	expect(tags.track == 3 && tags.has_cover, "the good tag is read");
	mu_tags_release(&tags);
	bytes = load("good.mp3", &size);
	tag_size = 10U + good.size;
	snprintf(changed, sizeof(changed), "%s/changed.mp3", test_folder);

	/* Cut at every length up to past the tag. */
	for (length = 0U; length <= tag_size + 64U && length <= size; length++) {
		output = fopen(changed, "wb");
		if (output == NULL || fwrite(bytes, 1U, length, output) != length)
			exit(2);
		fclose(output);
		error = mu_tags_read(changed, &tags);
		mu_tags_release(&tags);
		fd = open(changed, O_RDONLY);
		memset(&tags, 0, sizeof(tags));
		(void)mu_tags_id3(fd, length, &tags);
		mu_tags_release(&tags);
		close(fd);
	}

	/* One byte of the tag changed, 20000 ways. */
	copy = malloc(size);
	if (copy == NULL)
		exit(2);
	srand(77U);
	for (n = 0U; n < TEST_CHANGES; n++) {
		memcpy(copy, bytes, size);
		copy[(size_t)rand() % tag_size] ^= (unsigned char)(1 + rand() % 255);
		output = fopen(changed, "wb");
		if (output == NULL || fwrite(copy, 1U, size, output) != size)
			exit(2);
		fclose(output);
		if (n % 4U == 0U) {
			(void)mu_tags_read(changed, &tags);
			mu_tags_release(&tags);
		}
		fd = open(changed, O_RDONLY);
		memset(&tags, 0, sizeof(tags));
		(void)mu_tags_id3(fd, size, &tags);
		mu_tags_release(&tags);
		close(fd);
	}
	expect(1, "cuts and changes survived");
	free(copy);
	free(bytes);
}

/* The collection lists an MP3 whatever the case of its ending, with its tags. */
static void
check_library(
	void)
{
	const struct mu_song *songs;
	char folder[1024];
	char path[2048];
	unsigned char *bytes;
	size_t size;
	size_t count;
	FILE *output;
	int error;

	snprintf(folder, sizeof(folder), "%s/library", test_folder);
	if (mkdir(folder, 0700) != 0)
		exit(2);
	bytes = load("v23.mp3", &size);
	snprintf(path, sizeof(path), "%s/SONG.MP3", folder);
	output = fopen(path, "wb");
	if (output == NULL || fwrite(bytes, 1U, size, output) != size)
		exit(2);
	fclose(output);
	free(bytes);
	mu_library_set_cache("");
	error = mu_library_scan(folder);
	songs = mu_songs(&count);
	expect(error == 0 && count == 1U, "the MP3 is listed");
	if (count == 1U) {
		expect_text(songs[0].artist, "\xe6\xad\x8c\xe6\x89\x8b \xc3\xa9", "its artist in the list");
		expect(songs[0].track == 3 && songs[0].duration_ms >= 990, "its number and length");
	}
	mu_library_release();
}

/* Takes plain.flac apart: its STREAMINFO and where its frames begin. */
static void
flac_parts(
	void)
{
	size_t size;
	size_t at;
	size_t length;
	int last;

	test_flac = load("plain.flac", &size);
	if (size < 42U || memcmp(test_flac, "fLaC", 4U) != 0) {
		printf("plain.flac is not FLAC\n");
		exit(2);
	}
	test_streaminfo = test_flac + 8U;
	at = 4U;
	do {
		if (size - at < 4U)
			exit(2);
		last = (test_flac[at] & 0x80U) != 0U;
		length = (size_t)test_flac[at + 1U] << 16 | (size_t)test_flac[at + 2U] << 8 | test_flac[at + 3U];
		at += 4U;
		if (length > size - at)
			exit(2);
		at += length;
	} while (!last);
	test_frames = test_flac + at;
	test_frames_size = size - at;
}

/* Adds a metadata block: its last flag and type, its length (said, which may lie), then its bytes. */
static void
flac_block(
	struct test_bytes *run,
	unsigned type,
	int last,
	size_t said,
	const void *data,
	size_t size)
{
	unsigned char byte;

	byte = (unsigned char)(type | (last ? 0x80U : 0U));
	put(run, &byte, 1U);
	put_number(run, (uint32_t)said, 3U, 0);
	put(run, data, size);
}

/* Adds a little-endian 32-bit number. */
static void
put_le32(
	struct test_bytes *run,
	uint32_t value)
{
	unsigned char bytes[4];

	bytes[0] = (unsigned char)value;
	bytes[1] = (unsigned char)(value >> 8);
	bytes[2] = (unsigned char)(value >> 16);
	bytes[3] = (unsigned char)(value >> 24);
	put(run, bytes, 4U);
}

/* A Vorbis comment block's bytes: a vendor, the number said, then the comments. */
static void
comment_list(
	struct test_bytes *run,
	uint32_t said,
	const char *const *comments,
	size_t count)
{
	size_t length;
	size_t i;

	run->size = 0U;
	put_le32(run, 4U);
	put(run, "test", 4U);
	put_le32(run, said);
	for (i = 0U; i < count; i++) {
		length = strlen(comments[i]);
		put_le32(run, (uint32_t)length);
		put(run, comments[i], length);
	}
}

/* Adds a picture block of a type and the given bytes. */
static void
flac_picture(
	struct test_bytes *run,
	int last,
	unsigned type,
	const void *bytes,
	size_t size)
{
	static struct test_bytes data;

	data.size = 0U;
	put_number(&data, type, 4U, 0);
	put_number(&data, 10U, 4U, 0);
	put(&data, "image/jpeg", 10U);
	put_number(&data, 1U, 4U, 0);
	put(&data, "c", 1U);
	put(&data, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16U);
	put_number(&data, (uint32_t)size, 4U, 0);
	put(&data, bytes, size);
	flac_block(run, 6U, last, data.size, data.data, data.size);
}

/*
 * Writes a FLAC file: the given bytes first (ID3v2 tags), "fLaC", the
 * STREAMINFO, the blocks, the frames.  The blocks' last one is marked so.
 */
static const char *
write_flac(
	const char *name,
	const struct test_bytes *first,
	const struct test_bytes *blocks)
{
	static struct test_bytes file;
	static char path[1024];
	FILE *output;

	file.size = 0U;
	if (first != NULL)
		put(&file, first->data, first->size);
	put(&file, "fLaC", 4U);
	flac_block(&file, 0U, blocks->size == 0U, 34U, test_streaminfo, 34U);
	put(&file, blocks->data, blocks->size);
	put(&file, test_frames, test_frames_size);
	snprintf(path, sizeof(path), "%s/%s", test_folder, name);
	output = fopen(path, "wb");
	if (output == NULL || fwrite(file.data, 1U, file.size, output) != file.size)
		exit(2);
	fclose(output);
	return path;
}

/* The files ffmpeg tagged: comments and a cover, and one without tags. */
static void
check_flac_ffmpeg(
	void)
{
	static const char *const names[] = { "tagged.flac", "jpeg.flac" };
	static const char *const covers[] = { "cover.png", "cover.jpg" };
	struct mu_tags tags;
	unsigned char *cover;
	size_t cover_size;
	char path[1024];
	unsigned i;

	for (i = 0U; i < 2U; i++) {
		snprintf(path, sizeof(path), "%s/%s", test_folder, names[i]);
		read_song(path, &tags, names[i]);
		expect_text(tags.title, "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81\xae\xe9\xa1\x8c \xc3\xa9 \xf0\xa0\xae\xb7", "FLAC title");
		expect_text(tags.artist, "\xe6\xad\x8c\xe6\x89\x8b \xc3\xa9", "FLAC artist");
		expect_text(tags.album_artist, "Ensemble", "FLAC album artist");
		expect_text(tags.album, "\xe3\x82\xa2\xe3\x83\xab\xe3\x83\x90\xe3\x83\xa0", "FLAC album");
		expect(tags.track == 3, "FLAC track 3 of 12");
		expect(tags.duration_ms >= 990 && tags.duration_ms <= 1010, "FLAC one second");
		cover = load(covers[i], &cover_size);
		expect(tags.has_cover && tags.cover_size == cover_size && tags.cover != NULL &&
		       memcmp(tags.cover, cover, cover_size) == 0, "the FLAC cover's bytes");
		free(cover);
		mu_tags_release(&tags);
	}

	snprintf(path, sizeof(path), "%s/plain.flac", test_folder);
	read_song(path, &tags, "plain.flac");
	expect(tags.title[0] == '\0' && tags.artist[0] == '\0' && tags.album[0] == '\0' && tags.track == 0 && !tags.has_cover,
	       "no FLAC tags, nothing said");
	mu_tags_release(&tags);
}

/* The comments' names, the first of a name, and ID3v2 tags before the stream. */
static void
check_flac_comments(
	void)
{
	static const char *const mixed[] = {
		"NOEQUALS", "=empty", "title=Lower", "TITLE=Second", "Artist=A", "Album Artist=Band",
		"album=Disc", "tracknumber=3/12", "TRACKNUMBER=5", "COMMENT=x" };
	static const char *const joined[] = { "ALBUMARTIST=One", "Title=Right", "ALBUM=a\xff" "b\xc3" };
	static struct test_bytes blocks;
	static struct test_bytes list;
	static struct test_bytes first;
	static struct test_bytes body;
	struct mu_tags tags;
	const char *path;

	blocks.size = 0U;
	comment_list(&list, 10U, mixed, 10U);
	flac_block(&blocks, 4U, 1, list.size, list.data, list.size);
	path = write_flac("names.flac", NULL, &blocks);
	read_song(path, &tags, "comment names");
	expect_text(tags.title, "Lower", "a name in lower case, and the first of a name");
	expect_text(tags.artist, "A", "a mixed-case name");
	expect_text(tags.album_artist, "Band", "ALBUM ARTIST");
	expect_text(tags.album, "Disc", "album");
	expect(tags.track == 3, "the first TRACKNUMBER, 3 of 3/12");
	mu_tags_release(&tags);

	/* ID3v2 tags before the stream, one with a footer, and UTF-8 that is not. */
	body.size = 0U;
	text_frame(&body, 4U, "TIT2", 3U, "Wrong", 5U);
	first.size = 0U;
	put(&first, "ID3\4\0\0", 6U);
	put_number(&first, (uint32_t)body.size, 4U, 1);
	put(&first, body.data, body.size);
	put(&first, "ID3\4\0\x10", 6U);
	put_number(&first, (uint32_t)body.size, 4U, 1);
	put(&first, body.data, body.size);
	put(&first, "3DI\4\0\x10", 6U);
	put_number(&first, (uint32_t)body.size, 4U, 1);
	blocks.size = 0U;
	comment_list(&list, 3U, joined, 3U);
	flac_block(&blocks, 4U, 1, list.size, list.data, list.size);
	path = write_flac("after-id3.flac", &first, &blocks);
	read_song(path, &tags, "FLAC after ID3v2");
	expect_text(tags.title, "Right", "the FLAC comments, not the ID3 tag");
	expect_text(tags.album_artist, "One", "ALBUMARTIST");
	expect_text(tags.album, "a\xef\xbf\xbd" "b\xef\xbf\xbd", "bad UTF-8 in a comment");
	mu_tags_release(&tags);
}

/* The FLAC pictures chosen. */
static void
check_flac_pictures(
	void)
{
	static struct test_bytes blocks;
	static unsigned char large[MU_COVER_MAX + 1U];
	static const unsigned char jpeg[] = { 0xff, 0xd8, 0xff, 0xe0, 1, 2 };
	static const unsigned char png[] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a, 7 };
	struct mu_tags tags;
	const char *path;

	/* The front cover wins over an earlier picture, and the first front cover over a later. */
	blocks.size = 0U;
	flac_picture(&blocks, 0, 0U, png, sizeof(png));
	flac_picture(&blocks, 0, 3U, jpeg, sizeof(jpeg));
	flac_picture(&blocks, 1, 3U, png, sizeof(png));
	path = write_flac("front.flac", NULL, &blocks);
	read_song(path, &tags, "FLAC front cover");
	expect(tags.cover_size == sizeof(jpeg) && tags.cover != NULL && memcmp(tags.cover, jpeg, sizeof(jpeg)) == 0,
	       "the first FLAC front cover");
	mu_tags_release(&tags);

	/* Without a front cover, the first picture. */
	blocks.size = 0U;
	flac_picture(&blocks, 0, 0U, png, sizeof(png));
	flac_picture(&blocks, 1, 4U, jpeg, sizeof(jpeg));
	path = write_flac("first.flac", NULL, &blocks);
	read_song(path, &tags, "first FLAC picture");
	expect(tags.cover_size == sizeof(png) && tags.cover != NULL && memcmp(tags.cover, png, sizeof(png)) == 0,
	       "the first FLAC picture");
	mu_tags_release(&tags);

	/* Too large a picture and bytes of no picture are passed over; the one after them is kept. */
	blocks.size = 0U;
	memcpy(large, jpeg, sizeof(jpeg));
	flac_picture(&blocks, 0, 3U, large, sizeof(large));
	flac_picture(&blocks, 0, 3U, "GIF89a", 6U);
	flac_picture(&blocks, 1, 0U, png, sizeof(png));
	path = write_flac("large.flac", NULL, &blocks);
	read_song(path, &tags, "a FLAC picture too large");
	expect(tags.cover_size == sizeof(png) && tags.cover != NULL && memcmp(tags.cover, png, sizeof(png)) == 0,
	       "the picture after them");
	mu_tags_release(&tags);
}

/* Reads a FLAC file's tags from the marker at its start, as far as they go; the reader may not take the file. */
static void
read_flac_tags(
	const char *path,
	uint64_t size)
{
	struct mu_tags tags;
	int fd;

	fd = open(path, O_RDONLY);
	if (fd < 0)
		exit(2);
	memset(&tags, 0, sizeof(tags));
	(void)mu_tags_flac(fd, 0U, size, &tags);
	mu_tags_release(&tags);
	close(fd);
}

/* Lies and cuts in the blocks: read as far as they go, never past the bytes. */
static void
check_flac_damage(
	void)
{
	static const char *const kept[] = { "TITLE=Kept", "ARTIST=Who" };
	static const unsigned char jpeg[] = { 0xff, 0xd8, 0xff, 0xe0, 1, 2 };
	static struct test_bytes blocks;
	static struct test_bytes list;
	static struct test_bytes lie;
	struct mu_tags tags;
	const char *path;
	unsigned char *bytes;
	unsigned char *copy;
	size_t size;
	size_t area;
	size_t length;
	char changed[1024];
	struct stat status;
	FILE *output;
	unsigned n;
	int error;
	int fd;

	/* A number of comments of 2^32-1, and a comment longer than the block: what fits is taken. */
	blocks.size = 0U;
	comment_list(&list, 0xffffffffU, kept, 1U);
	put_le32(&list, 0xfffffff0U);
	put(&list, "ARTIST=lost", 11U);
	flac_block(&blocks, 4U, 1, list.size, list.data, list.size);
	path = write_flac("lies.flac", NULL, &blocks);
	read_song(path, &tags, "lying comments");
	expect_text(tags.title, "Kept", "the comment that fits");
	expect(tags.artist[0] == '\0', "the lying comment is not read");
	mu_tags_release(&tags);

	/* A vendor string and a picture's lengths past the block: nothing from them, the next block read. */
	blocks.size = 0U;
	lie.size = 0U;
	put_le32(&lie, 0xffffffffU);
	put(&lie, "x", 1U);
	flac_block(&blocks, 4U, 0, lie.size, lie.data, lie.size);
	lie.size = 0U;
	put_number(&lie, 3U, 4U, 0);
	put_number(&lie, 0xffffffffU, 4U, 0);
	put(&lie, "image/jpeg", 10U);
	flac_block(&blocks, 6U, 0, lie.size, lie.data, lie.size);
	lie.size = 0U;
	put_number(&lie, 3U, 4U, 0);
	put_number(&lie, 0U, 4U, 0);
	put_number(&lie, 0U, 4U, 0);
	put(&lie, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16U);
	put_number(&lie, 0xffffffffU, 4U, 0);
	put(&lie, jpeg, sizeof(jpeg));
	flac_block(&blocks, 6U, 0, lie.size, lie.data, lie.size);
	flac_picture(&blocks, 1, 0U, jpeg, sizeof(jpeg));
	path = write_flac("past.flac", NULL, &blocks);
	read_song(path, &tags, "lying lengths");
	expect(tags.title[0] == '\0', "no title from the lying vendor");
	expect(tags.cover_size == sizeof(jpeg), "the good picture after the lying ones");
	mu_tags_release(&tags);

	/* A block said longer than the file: the blocks before it are kept. */
	blocks.size = 0U;
	comment_list(&list, 2U, kept, 2U);
	flac_block(&blocks, 4U, 0, list.size, list.data, list.size);
	flac_block(&blocks, 6U, 1, 0xffffffU, jpeg, sizeof(jpeg));
	path = write_flac("longer.flac", NULL, &blocks);
	read_flac_tags(path, 0xffffffffU);
	error = stat(path, &status);
	fd = open(path, O_RDONLY);
	if (error != 0 || fd < 0)
		exit(2);
	memset(&tags, 0, sizeof(tags));
	error = mu_tags_flac(fd, 0U, (uint64_t)status.st_size, &tags);
	close(fd);
	expect(error == 0, "a block longer than the file");
	expect_text(tags.title, "Kept", "the block before it is kept");
	mu_tags_release(&tags);

	/* A whole good file for the cuts and changes. */
	blocks.size = 0U;
	comment_list(&list, 2U, kept, 2U);
	flac_block(&blocks, 4U, 0, list.size, list.data, list.size);
	flac_picture(&blocks, 1, 3U, jpeg, sizeof(jpeg));
	path = write_flac("good.flac", NULL, &blocks);
	read_song(path, &tags, "the good FLAC");
	expect(tags.has_cover && strcmp(tags.artist, "Who") == 0, "the good FLAC is read");
	mu_tags_release(&tags);
	bytes = load("good.flac", &size);
	area = 4U + 4U + 34U + blocks.size;
	snprintf(changed, sizeof(changed), "%s/changed.flac", test_folder);

	/* Cut at every length up to past the blocks. */
	for (length = 0U; length <= area + 64U && length <= size; length++) {
		output = fopen(changed, "wb");
		if (output == NULL || fwrite(bytes, 1U, length, output) != length)
			exit(2);
		fclose(output);
		error = mu_tags_read(changed, &tags);
		mu_tags_release(&tags);
		read_flac_tags(changed, length);
	}

	/* One byte of the blocks changed, 20000 ways. */
	copy = malloc(size);
	if (copy == NULL)
		exit(2);
	srand(78U);
	for (n = 0U; n < TEST_CHANGES; n++) {
		memcpy(copy, bytes, size);
		copy[(size_t)rand() % area] ^= (unsigned char)(1 + rand() % 255);
		output = fopen(changed, "wb");
		if (output == NULL || fwrite(copy, 1U, size, output) != size)
			exit(2);
		fclose(output);
		if (n % 4U == 0U) {
			(void)mu_tags_read(changed, &tags);
			mu_tags_release(&tags);
		}
		read_flac_tags(changed, size);
	}
	expect(1, "FLAC cuts and changes survived");
	free(copy);
	free(bytes);
}

/* The collection lists a FLAC file whatever the case of its ending, with its tags. */
static void
check_flac_library(
	void)
{
	const struct mu_song *songs;
	char folder[1024];
	char path[2048];
	unsigned char *bytes;
	size_t size;
	size_t count;
	FILE *output;
	int error;

	snprintf(folder, sizeof(folder), "%s/library-flac", test_folder);
	if (mkdir(folder, 0700) != 0)
		exit(2);
	bytes = load("tagged.flac", &size);
	snprintf(path, sizeof(path), "%s/SONG.FLAC", folder);
	output = fopen(path, "wb");
	if (output == NULL || fwrite(bytes, 1U, size, output) != size)
		exit(2);
	fclose(output);
	free(bytes);
	mu_library_set_cache("");
	error = mu_library_scan(folder);
	songs = mu_songs(&count);
	expect(error == 0 && count == 1U, "the FLAC file is listed");
	if (count == 1U) {
		expect_text(songs[0].artist, "\xe6\xad\x8c\xe6\x89\x8b \xc3\xa9", "its FLAC artist in the list");
		expect(songs[0].track == 3 && songs[0].duration_ms >= 990, "its FLAC number and length");
	}
	mu_library_release();
}

/* Runs the checks. */
int
main(
	int argc,
	char **argv)
{
	size_t size;

	if (argc < 2)
		return 2;
	setvbuf(stdout, NULL, _IOLBF, 0U);
	test_folder = argv[1];
	test_audio = load("plain.mp3", &size);
	test_audio_size = size;
	check_ffmpeg();
	check_texts();
	check_pictures();
	check_forms();
	check_v1();
	check_damage();
	check_library();
	flac_parts();
	check_flac_ffmpeg();
	check_flac_comments();
	check_flac_pictures();
	check_flac_damage();
	check_flac_library();
	free(test_flac);
	free(test_audio);
	if (test_failures != 0UL) {
		printf("music-tags-host-test: FAIL (%lu of %lu)\n", test_failures, test_checks);
		return 1;
	}
	printf("music-tags-host-test: PASS (%lu checks)\n", test_checks);
	return 0;
}
