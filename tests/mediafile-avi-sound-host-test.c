/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the sound formats the AVI reader names: writes an AVI file
 * with one sound stream for each form of samples, opens it, and compares the
 * name of the codec with the form, which the decoder chooses by.
 *
 *   mediafile-avi-sound-host-test DIRECTORY
 */

#include "userland/desktop/mediafile/mediafile.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* One form of samples and the name its track must have ("" for none). */
struct sound_case {
	unsigned tag;		/* wFormatTag */
	unsigned sub;		/* the tag in the extensible form's sub-format */
	unsigned bits;		/* the bits of a sample */
	const char *name;	/* the codec's name; NULL when the stream makes no track */
};

static const struct sound_case sound_cases[] = {
	{ 0x0001U, 0U, 8U, "pcm_u8" },
	{ 0x0001U, 0U, 16U, "pcm_s16le" },
	{ 0x0001U, 0U, 24U, "pcm_s24le" },
	{ 0x0001U, 0U, 32U, "pcm_s32le" },
	{ 0x0003U, 0U, 32U, "pcm_f32le" },
	{ 0xfffeU, 0x0001U, 24U, "pcm_s24le" },
	{ 0xfffeU, 0x0003U, 32U, "pcm_f32le" },
	{ 0x0001U, 0U, 12U, "" },
	{ 0x0003U, 0U, 64U, NULL }
};

/* The file being written, and how many of its bytes are used. */
static unsigned char file_bytes[1024];
static size_t file_length;

static void put_text(const char *text);
static void put_number(uint32_t value, size_t size);
static void set_length(size_t place);
static void build_file(const struct sound_case *wanted);
static int check_case(const char *directory, const struct sound_case *wanted);

/* Runs the cases. */
int
main(
	int argc,
	char **argv)
{
	size_t index;
	int failed;
	int bad;

	/* The directory of the files. */
	if (argc != 2)
		return 2;

	/* Each form of samples. */
	bad = 0;
	for (index = 0; index < sizeof(sound_cases) / sizeof(sound_cases[0]); index++) {
		failed = check_case(argv[1], &sound_cases[index]);
		if (failed)
			bad = 1;
	}

	/* Reports the result. */
	if (bad) {
		printf("mediafile-avi-sound: FAIL\n");
		return 1;
	}
	printf("mediafile-avi-sound: PASS\n");
	return 0;
}

/* Adds a chunk's name. */
static void
put_text(
	const char *text)
{
	memcpy(file_bytes + file_length, text, 4U);
	file_length += 4U;
}

/* Adds a little-endian number. */
static void
put_number(
	uint32_t value,
	size_t size)
{
	size_t index;

	/* The low byte first. */
	for (index = 0; index < size; index++) {
		file_bytes[file_length] = (unsigned char)(value >> (8U * index));
		file_length++;
	}
}

/* Writes the length of the chunk whose length field is at place. */
static void
set_length(
	size_t place)
{
	size_t end;

	/* The bytes after the field, written into it. */
	end = file_length;
	file_length = place;
	put_number((uint32_t)(end - place - 4U), 4U);
	file_length = end;
}

/* Makes an AVI file of one sound stream with one packet. */
static void
build_file(
	const struct sound_case *wanted)
{
	size_t headers;
	size_t stream;
	size_t index;

	/* The RIFF header and the header list with its avih. */
	memset(file_bytes, 0, sizeof(file_bytes));
	file_length = 0;
	put_text("RIFF");
	put_number(0U, 4U);
	put_text("AVI ");
	put_text("LIST");
	headers = file_length;
	put_number(0U, 4U);
	put_text("hdrl");
	put_text("avih");
	put_number(56U, 4U);
	for (index = 0; index < 14U; index++)
		put_number(0U, 4U);

	/* The stream's header: 48000 blocks a second. */
	put_text("LIST");
	stream = file_length;
	put_number(0U, 4U);
	put_text("strl");
	put_text("strh");
	put_number(56U, 4U);
	put_text("auds");
	for (index = 0; index < 4U; index++)
		put_number(0U, 4U);
	put_number(1U, 4U);
	put_number(48000U, 4U);
	put_number(0U, 4U);
	put_number(4U, 4U);
	put_number(0U, 4U);
	put_number(0U, 4U);
	put_number(wanted->bits / 8U, 4U);
	put_number(0U, 4U);
	put_number(0U, 4U);

	/* Its format: one channel, and the extensible form's sub-format. */
	put_text("strf");
	put_number(40U, 4U);
	put_number(wanted->tag, 2U);
	put_number(1U, 2U);
	put_number(48000U, 4U);
	put_number(48000U * (wanted->bits / 8U), 4U);
	put_number(wanted->bits / 8U, 2U);
	put_number(wanted->bits, 2U);
	put_number(22U, 2U);
	put_number(wanted->bits, 2U);
	put_number(4U, 4U);
	put_number(wanted->sub, 4U);
	for (index = 0; index < 3U; index++)
		put_number(0U, 4U);
	set_length(stream);
	set_length(headers);

	/* The packets. */
	put_text("LIST");
	stream = file_length;
	put_number(0U, 4U);
	put_text("movi");
	put_text("00wb");
	put_number(48U, 4U);
	file_length += 48U;
	set_length(stream);
	set_length(4U);
}

/* Writes and opens the file of one case; returns 1 when its track is not the wanted one. */
static int
check_case(
	const char *directory,
	const struct sound_case *wanted)
{
	const struct media_track *track;
	struct media_file *file;
	const char *name;
	char path[512];
	FILE *output;
	unsigned count;
	int compared;
	int error;

	/* Writes the file. */
	build_file(wanted);
	snprintf(path, sizeof(path), "%s/%04x-%x-%u.avi", directory, wanted->tag, wanted->sub, wanted->bits);
	output = fopen(path, "wb");
	if (output == NULL)
		return 1;
	(void)fwrite(file_bytes, 1U, file_length, output);
	fclose(output);

	/* The track's name, or none when the file has no track. */
	name = NULL;
	file = NULL;
	error = media_file_open(path, &file);
	if (error == 0) {
		count = media_file_track_count(file);
		if (count > 0U) {
			track = media_file_track(file, 0U);
			name = track->codec_name;
		}
	}

	/* Compares it. */
	compared = 1;
	if (name == NULL && wanted->name == NULL)
		compared = 0;
	if (name != NULL && wanted->name != NULL)
		compared = strcmp(name, wanted->name);
	if (compared != 0) {
		if (name == NULL)
			name = "(no track)";
		printf("DIFF tag %04x sub %x bits %u: got %s (open %d)\n", wanted->tag, wanted->sub, wanted->bits, name, error);
	}

	/* Done with the file. */
	if (file != NULL)
		media_file_close(file);
	if (compared != 0)
		return 1;
	return 0;
}
