/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The maker of the loader menu's font tables.
 *
 * A host program: it draws the characters of the three Mahora faces at one
 * size each with libtruetype and writes them as the C source of the tables
 * of bootloader/common/menu-font.h.  The source it writes is kept in the
 * tree, so an ordinary build does not run it.
 *
 *   loader-font Mahora-Regular.ttf Mahora-Bold.ttf Mahora-Mono.ttf menu-font-data.c
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <truetype/truetype.h>

/* The most bytes of bits one face's table may hold. */
#define BITS_MAX	131072U

/* The most characters one face's table may hold. */
#define GLYPHS_MAX	128U

/* The widest and tallest box of a character at the size the table is drawn at. */
#define BOX_MAX		128U

/* How many times the size of the em a face is measured at, for sixteenths. */
#define ADVANCE_STEPS	16U

/* How many bytes one line of the written bits holds. */
#define LINE_BYTES	16U

/* One face of the three the menu draws with, and the size of its table. */
struct face_request {
	const char *name;
	unsigned em;
	int extended;
};

/* The entry of one character, as it is written into the table. */
struct glyph_entry {
	uint32_t character;
	unsigned advance;
	unsigned offset;
	unsigned width;
	unsigned height;
	int left;
	int top;
};

/* The faces in the order the arguments name them; only the first has the dash and the quotation marks. */
static const struct face_request face_requests[3] = {
	{ "regular", 64U, 1 },
	{ "bold", 40U, 0 },
	{ "mono", 48U, 0 }
};

/* The characters past the ASCII ones that the extended face holds, in order. */
static const uint32_t extended_characters[3] = { 0x2013U, 0x201cU, 0x201dU };

/* The bits of the face being drawn; refilled for each face. */
static uint8_t face_bits[BITS_MAX];

/* How many bytes of face_bits are used by the face being drawn. */
static unsigned face_bits_used;

/* The entries of the face being drawn; refilled for each face. */
static struct glyph_entry face_glyphs[GLYPHS_MAX];

/* How many entries of face_glyphs are used by the face being drawn. */
static unsigned face_glyph_count;

static uint8_t *read_file(const char *path, size_t *size);
static int add_character(struct truetype_face *face, unsigned em, uint32_t character);
static int write_face(FILE *output, const struct face_request *request, const char *path);
static void write_tables(FILE *output, const struct face_request *request, const struct truetype_metrics *metrics);
static void write_header(FILE *output);

/*
 * Draws the three faces and writes their tables to the named file.
 */
int
main(
	int argc,
	char **argv)
{
	FILE *output;
	unsigned index;
	int error;

	/* Refuses a command line without the three fonts and the output. */
	if (argc != 5) {
		fprintf(stderr, "usage: loader-font regular.ttf bold.ttf mono.ttf output.c\n");
		return 2;
	}

	/* Opens the file the tables are written to. */
	output = fopen(argv[4], "w");
	if (output == NULL) {
		fprintf(stderr, "loader-font: cannot write %s\n", argv[4]);
		return 1;
	}
	write_header(output);

	/* Draws and writes the faces in turn. */
	for (index = 0U; index < 3U; index++) {
		error = write_face(output, &face_requests[index], argv[1 + index]);
		if (error != 0) {
			fclose(output);
			return 1;
		}
	}

	/* Writes out what is buffered, so a full disk is reported. */
	error = fclose(output);
	if (error != 0) {
		fprintf(stderr, "loader-font: cannot write %s\n", argv[4]);
		return 1;
	}

	/* Succeeded: the tables are written. */
	return 0;
}

/* Reads a whole file into memory the caller frees; NULL when it cannot. */
static uint8_t *
read_file(
	const char *path,
	size_t *size)
{
	FILE *input;
	uint8_t *data;
	long length;
	size_t got;

	/* Opens the file and finds its length. */
	input = fopen(path, "rb");
	if (input == NULL)
		return NULL;
	fseek(input, 0L, SEEK_END);
	length = ftell(input);
	fseek(input, 0L, SEEK_SET);

	/* Refuses a file with nothing in it. */
	if (length <= 0L) {
		fclose(input);
		return NULL;
	}

	/* Reads the bytes. */
	data = malloc((size_t)length);
	if (data == NULL) {
		fclose(input);
		return NULL;
	}
	got = fread(data, 1U, (size_t)length, input);
	fclose(input);
	if (got != (size_t)length) {
		free(data);
		return NULL;
	}
	*size = (size_t)length;

	/* Succeeded: the caller owns the bytes. */
	return data;
}

/* Draws one character of an open face and appends its entry and bits. */
static int
add_character(
	struct truetype_face *face,
	unsigned em,
	uint32_t character)
{
	static uint8_t picture[BOX_MAX * BOX_MAX];
	struct truetype_glyph fine;
	struct truetype_glyph drawn;
	struct glyph_entry *entry;
	unsigned glyph;
	unsigned row;
	unsigned column;
	unsigned row_bytes;
	unsigned level;
	uint8_t packed;
	int error;

	/* Refuses a character the face does not have. */
	glyph = truetype_glyph_index(face, character);
	if (glyph == 0U) {
		fprintf(stderr, "loader-font: no glyph for U+%04X\n", (unsigned)character);
		return -1;
	}

	/* Measures the advance at sixteen times the em, which gives sixteenths of a pixel at the em. */
	error = truetype_set_pixel_size(face, em * ADVANCE_STEPS);
	if (error != 0)
		return -1;
	error = truetype_glyph_metrics(face, glyph, &fine);
	if (error != 0)
		return -1;

	/* Draws the character at the table's own size. */
	error = truetype_set_pixel_size(face, em);
	if (error != 0)
		return -1;
	error = truetype_render_glyph(face, glyph, &drawn, picture, BOX_MAX, sizeof(picture));
	if (error != 0) {
		fprintf(stderr, "loader-font: cannot draw U+%04X\n", (unsigned)character);
		return -1;
	}

	/* Refuses a character whose numbers do not fit the table's fields. */
	if (face_glyph_count >= GLYPHS_MAX || drawn.width > 255U || drawn.height > 255U ||
	    drawn.left < -128 || drawn.left > 127 || drawn.top < -128 || drawn.top > 127 ||
	    fine.advance < 0 || fine.advance > 65535) {
		fprintf(stderr, "loader-font: U+%04X does not fit the table\n", (unsigned)character);
		return -1;
	}

	/* Records where the character sits and where its bits start. */
	entry = &face_glyphs[face_glyph_count];
	entry->character = character;
	entry->advance = (unsigned)fine.advance;
	entry->offset = face_bits_used;
	entry->width = drawn.width;
	entry->height = drawn.height;
	entry->left = drawn.left;
	entry->top = drawn.top;
	face_glyph_count++;

	/* Packs each row as four bits a pixel, the left pixel of a pair in the high half. */
	row_bytes = (drawn.width + 1U) / 2U;
	for (row = 0U; row < drawn.height; row++) {
		if (face_bits_used + row_bytes > BITS_MAX)
			return -1;
		for (column = 0U; column < drawn.width; column++) {
			/* Rounds the eight bits of coverage to the nearest of sixteen levels. */
			level = ((unsigned)picture[row * BOX_MAX + column] * 15U + 127U) / 255U;
			packed = face_bits[face_bits_used + column / 2U];
			if ((column & 1U) == 0U)
				packed = (uint8_t)(level << 4);
			else
				packed = (uint8_t)(packed | level);
			face_bits[face_bits_used + column / 2U] = packed;
		}
		face_bits_used += row_bytes;
	}

	/* Succeeded. */
	return 0;
}

/* Draws every character of one face and writes its tables. */
static int
write_face(
	FILE *output,
	const struct face_request *request,
	const char *path)
{
	struct truetype_face *face;
	struct truetype_metrics metrics;
	uint8_t *data;
	size_t size;
	uint32_t character;
	unsigned index;
	int error;

	/* Reads and opens the font. */
	data = read_file(path, &size);
	if (data == NULL) {
		fprintf(stderr, "loader-font: cannot read %s\n", path);
		return -1;
	}
	error = truetype_open(data, size, 0U, &face);
	if (error != 0) {
		fprintf(stderr, "loader-font: cannot open %s\n", path);
		free(data);
		return -1;
	}

	/* Takes the face's measures at the table's size. */
	error = truetype_set_pixel_size(face, request->em);
	if (error == 0)
		error = truetype_metrics(face, &metrics);
	if (error != 0) {
		truetype_close(face);
		free(data);
		return -1;
	}

	/* Draws the printable ASCII characters. */
	face_bits_used = 0U;
	face_glyph_count = 0U;
	for (character = 0x20U; character <= 0x7eU; character++) {
		error = add_character(face, request->em, character);
		if (error != 0) {
			truetype_close(face);
			free(data);
			return -1;
		}
	}

	/* Draws the dash and the quotation marks of the extended face, which follow ASCII. */
	if (request->extended != 0) {
		for (index = 0U; index < 3U; index++) {
			error = add_character(face, request->em, extended_characters[index]);
			if (error != 0) {
				truetype_close(face);
				free(data);
				return -1;
			}
		}
	}
	truetype_close(face);
	free(data);
	write_tables(output, request, &metrics);

	/* Succeeded. */
	return 0;
}

/* Writes the bits, the entries and the face of one drawn face. */
static void
write_tables(
	FILE *output,
	const struct face_request *request,
	const struct truetype_metrics *metrics)
{
	const struct glyph_entry *entry;
	unsigned index;

	/* Writes the bits, sixteen bytes a line. */
	fprintf(output, "\n/* The bits of the %s face: %u characters. */\n", request->name, face_glyph_count);
	fprintf(output, "static const uint8_t %s_bits[%u] = {\n", request->name, face_bits_used);
	for (index = 0U; index < face_bits_used; index++) {
		if (index % LINE_BYTES == 0U)
			fprintf(output, "\t");
		fprintf(output, "0x%02x,", face_bits[index]);
		if (index % LINE_BYTES == LINE_BYTES - 1U || index + 1U == face_bits_used)
			fprintf(output, "\n");
	}
	fprintf(output, "};\n");

	/* Writes the entries: character, advance, offset, width, height, left, top. */
	fprintf(output, "\n/* The characters of the %s face, in the order of their numbers. */\n", request->name);
	fprintf(output, "static const struct zbl_font_glyph %s_glyphs[%u] = {\n", request->name, face_glyph_count);
	for (index = 0U; index < face_glyph_count; index++) {
		entry = &face_glyphs[index];
		fprintf(output, "\t{ 0x%04x, %u, %u, %u, %u, %d, %d },\n",
			(unsigned)entry->character, entry->advance, entry->offset,
			entry->width, entry->height, entry->left, entry->top);
	}
	fprintf(output, "};\n");

	/* Writes the face itself: em, ascent, descent, count, entries, bits. */
	fprintf(output, "\nconst struct zbl_font zbl_font_%s = {\n", request->name);
	fprintf(output, "\t%u, %d, %d, %u, %s_glyphs, %s_bits\n", request->em, metrics->ascent, metrics->descent, face_glyph_count, request->name, request->name);
	fprintf(output, "};\n");
}

/* Writes the comments and the include that begin the written source. */
static void
write_header(
	FILE *output)
{
	fprintf(output, "/*\n * zedBSD\n * Copyright (C) 2026 Awe Morris\n *\n * SPDX-License-Identifier: Zlib\n */\n\n");
	fprintf(output, "/*\n");
	fprintf(output, " * The font tables of the loader's menu: the Mahora fonts (zlib License,\n");
	fprintf(output, " * userland/desktop/fonts/mahora) drawn at one size each, four bits a pixel.\n");
	fprintf(output, " *\n");
	fprintf(output, " * Made by mk/tools/loader-font.c; do not edit.  To make it again:\n");
	fprintf(output, " * loader-font Mahora-Regular.ttf Mahora-Bold.ttf Mahora-Mono.ttf menu-font-data.c\n");
	fprintf(output, " */\n\n");
	fprintf(output, "#include \"menu-font.h\"\n");
}
