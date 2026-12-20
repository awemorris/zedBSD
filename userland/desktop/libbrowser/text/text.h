/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Text: the fonts, the glyphs of a code point at
 * a size, their advances and coverage bitmaps, and where a line may break.
 *
 * The first pass uses the fonts of the compositor image through libtruetype
 * at whole pixel sizes: a sans font (Inter), a monospace font (JetBrains
 * Mono) and a fallback for the characters the others lack (Droid Sans
 * Fallback, for Japanese).  Serif maps to the sans font until the image has
 * a serif font.  Bold is the regular glyph widened by a pixel; there is no
 * kerning or shaping yet.
 *
 * A page adds the faces its @font-face rules load after
 * those: each under its family, weights and style, which a style's
 * font-family finds before the sans font.
 *
 * The files of the default fonts are read once for the process and every
 * text system opens its faces on the same bytes (a web font's file stays
 * with the page that loads it).  The fallback face is opened when a
 * character first needs it.  The glyph cache is forgotten whole by
 * text_system_trim once it holds more than a limit.
 */

#ifndef KEILAND_BROWSER_TEXT_H
#define KEILAND_BROWSER_TEXT_H

#include "base/base.h"
#include "userland/desktop/paths.h"

/* The faces a text system holds: sans, monospace, the fallback, then the page's web fonts. */
#define TEXT_FACE_SANS		0
#define TEXT_FACE_MONO		1
#define TEXT_FACE_FALLBACK	2
#define TEXT_FACE_WEB		3
#define TEXT_WEB_FACES		24
#define TEXT_FACES		(TEXT_FACE_WEB + TEXT_WEB_FACES)

/* The default companions of the sans face (text_default_path): its bold face and the monospaced fallback of its signs. */
#define TEXT_PATH_BOLD		TEXT_FACE_WEB
#define TEXT_PATH_FALLBACK_MONO	(TEXT_FACE_WEB + 1)
#define TEXT_PATHS		(TEXT_FACE_WEB + 2)

struct truetype_face;
struct truetype_glyph_outline;
struct text_glyph_entry;

/*
 * The paths of the fonts to open (NULL leaves a face out; the sans face is
 * required).
 */
struct text_font_paths {
	const char *sans;
	const char *mono;
	const char *fallback;
};

/*
 * The paths of the sans face's companions: the font of its bold glyphs
 * and the monospaced fallback of the signs the sans and monospace faces
 * lack (NULL or empty for none).
 */
struct text_font_companions {
	const char *bold;
	const char *fallback_mono;
};

/*
 * The bytes of a font file, which never change once read, and how many
 * hold them: the face of each text system opened on them (the page's and
 * a drawing thread's), and each committed frame that draws with them.
 * The last to let go frees them; refs is changed atomically.
 */
struct text_bytes {
	unsigned refs;
	struct wb_buffer data;
	/* The bytes of the file counted as the process's font memory (given back when the last hold lets go). */
	size_t counted;
};

/*
 * One font file and its face.
 */
struct text_face {
	struct text_bytes *bytes;
	struct truetype_face *face;
	int open;
};

/*
 * A web font's face in its family: the family's key (an
 * opaque pointer the caller matches by identity, the page's atom of the
 * name), the weights the face covers, whether it is italic, and the face.
 */
struct text_family {
	const void *family;
	int weight_min;
	int weight_max;
	int italic;
	int face;
};

/*
 * A font as a style selects it: a face, its size (in pixels, fractional:
 * the layout measures with it), the whole pixel size its glyphs are drawn
 * at, and whether it is drawn bold.
 */
struct text_font {
	int face;
	float size;
	unsigned pixels;
	int bold;
};

/*
 * The vertical measures of a font, in pixels.
 */
struct text_metrics {
	int ascent;
	int descent;
	int line_height;
};

/*
 * One glyph as the layout and the painting use it: the face that has it,
 * its index, its advance (in whole pixels, and in 1/64 pixels from the
 * font's design units at the font's fractional size) and, once drawn, its
 * coverage bitmap (one byte a pixel, width by height, placed left and top
 * from the pen and baseline).  The box (width, height, left and top) is
 * known before the bitmap is drawn: width is the bitmap's stride, a pixel
 * wider than the outline, and width and height are zero for a glyph
 * without ink.
 */
struct text_glyph {
	int face;
	unsigned index;
	int advance;
	int32_t advance_units;
	int width;
	int height;
	int left;
	int top;
	const uint8_t *bitmap;
};

/*
 * The fonts of a page and the cache of the glyphs drawn from them.
 */
struct text_system {
	struct text_face faces[TEXT_FACES];
	struct text_family families[TEXT_WEB_FACES];
	int family_count;
	struct text_glyph_entry **cache;
	size_t cache_capacity;
	size_t cache_count;
	/* The bytes the cached glyphs hold (their records and bitmaps), which text_system_trim weighs. */
	size_t cache_bytes;
	/*
	 * A number no other text system had, taken when the system opens and
	 * each time its cached glyphs are forgotten: a renderer that keeps
	 * places of glyph bitmaps keeps them only while the number is the same.
	 */
	uint64_t generation;
	/* The fallback font's path while it is not opened yet (NULL: none, or opened or tried). */
	char *fallback_path;
};

/* Fonts (font.c). */
int text_system_open(struct text_system *system, const struct text_font_paths *paths);
int text_system_open_with(struct text_system *system, const struct text_font_paths *paths, const struct text_font_companions *companions);
const char *text_default_path(int face);
void text_system_close(struct text_system *system);
void text_select_font(const struct text_system *system, int monospace, float size, int weight, struct text_font *font);
int text_add_face(struct text_system *system, const void *family, int weight_min, int weight_max, int italic, struct wb_buffer *data);
int text_select_family(const struct text_system *system, const void *family, int weight, int italic, struct text_font *font);
struct text_bytes *text_face_bytes(const struct text_system *system, int face);
void text_bytes_release(struct text_bytes *bytes);
int text_system_use_face(struct text_system *system, int face, struct text_bytes *bytes, int *changed);

/* The most bytes a text system's cached glyphs hold before text_system_trim forgets them all. */
#define TEXT_GLYPH_CACHE_BYTES	((size_t)4 * 1024 * 1024)

int text_system_trim(struct text_system *system, size_t limit);

/* Web font files (woff.c). */
int text_font_file(const unsigned char *bytes, size_t length, struct wb_buffer *sfnt);
int text_font_metrics(struct text_system *system, const struct text_font *font, struct text_metrics *metrics);
int text_glyph(struct text_system *system, const struct text_font *font, uint32_t code_point, int with_bitmap, struct text_glyph *glyph);
int text_glyph_advance(struct text_system *system, const struct text_font *font, uint32_t code_point, int *advance);
int text_glyph_outline(struct text_system *system, const struct text_font *font, uint32_t code_point, struct truetype_glyph_outline *outline, unsigned *units_per_em, int *face);
int text_font_char_widths(struct text_system *system, const struct text_font *font, int *average, int *maximum);

/* Line breaking (linebreak.c). */
int text_is_space(uint32_t code_point);
int text_break_between(uint32_t before, uint32_t after);

#endif
