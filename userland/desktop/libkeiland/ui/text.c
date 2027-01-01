/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text of the library: UTF-8 strings drawn from TrueType fonts
 * (libtruetype) onto the canvas.
 *
 * A main font draws what it can, with its companions
 * (truetype_open_companions: Mahora Bold for its bold glyphs, the
 * monospaced fallback for the signs and letters it lacks), and a fallback
 * font (optional) the characters they lack, such as Japanese in file
 * names.  Every glyph is drawn once per size into a cache of coverage
 * bitmaps.  A bold glyph without a bold face is the regular one's outline
 * widened as a vector by libtruetype (truetype_set_bold), drawn
 * with the same anti-aliasing as a regular one.  There is no kerning and no shaping:
 * file names and labels are set one character after another, except that a
 * Devanagari or Bengali vowel sign written after its consonant and drawn before
 * it is drawn there (truetype_indic_order), a Thai or Lao tone mark over
 * a vowel mark is drawn higher (truetype_tone_raised), and an Arabic letter
 * takes the form its neighbours give it (truetype_arabic_form).
 *
 * A string with right-to-left text is drawn in the order it is read
 * (truetype_bidi_runs), its direction that of its first strong character; it
 * still starts at the left end it was given.
 *
 * A character neither font has is looked for in the colour emoji font
 * (KL_TEXT_EMOJI, opened the first time one is drawn) and
 * drawn in its colours (userland/desktop/picture/color-glyph.c).
 *
 * A Latin, Greek or Cyrillic letter the main font has only from its monospaced
 * companion takes the font of those letters (truetype_script_letter).
 * A character of Arabic, Hebrew, Thai or Hangul takes its script's font
 * before the fallbacks, and a sign or a letter no other font has takes the font of
 * signs or of another script that has it (libtruetype's truetype_script_of
 * and truetype_script_last); each is opened the first time it is needed.
 */

#include <keiland/keiland.h>

#include "internal.h"
#include "../../picture/color-glyph.h"
#include "userland/desktop/line-start.h"
#include "userland/desktop/paths.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <truetype/truetype.h>
#ifdef _MSC_VER
#include <io.h>
#else
#include <unistd.h>
#endif

/* How many slots the glyph cache has (a power of two: a slot is a hash's low bits); it is emptied when three quarters are used. */
#define TEXT_CACHE_SIZE		4096U

/* The largest font file read, in bytes. */
#define TEXT_FONT_MAX		(64U * 1024U * 1024U)

/* The largest size in pixels a glyph is drawn at (the cache's key keeps eight bits of it). */
#define TEXT_PIXELS_MAX		255U

/*
 * A C runtime that tells text files from binary ones (Windows') opens a
 * font with O_BINARY, so that its bytes are read as they are; elsewhere
 * there is no such flag.
 */
#ifndef O_BINARY
#define O_BINARY		0
#endif

/* The ellipsis put where a string is cut, in UTF-8, and the three dots used when no font has it. */
#define TEXT_ELLIPSIS		"\xe2\x80\xa6"
#define TEXT_ELLIPSIS_PLAIN	"..."

/* The code point drawn for bytes that are not UTF-8. */
#define TEXT_REPLACEMENT	0xfffdU

/*
 * The faces of struct kl_text: the main one, the Japanese fallback, the
 * fallback the program named, the colour emoji font, then the scripts' and
 * signs' fonts (the face of a script is TEXT_FACE_SCRIPT + enum
 * truetype_script - 1).
 */
#define TEXT_FACE_MAIN		0
#define TEXT_FACE_JA		1
#define TEXT_FACE_FALLBACK	2
#define TEXT_FACE_EMOJI		3
#define TEXT_FACE_SCRIPT	4

/* The Arabic letters that have forms, and the marks of a direction, which are not seen. */
#define TEXT_ARABIC_FIRST	0x0621U
#define TEXT_ARABIC_LAST	0x06d3U
#define TEXT_MARK_LEFT		0x200eU
#define TEXT_MARK_RIGHT		0x200fU

_Static_assert(KL_TEXT_FACES >= TEXT_FACE_SCRIPT + TRUETYPE_SCRIPTS, "struct kl_text has a face for each script");
_Static_assert(KL_TEXT_FACES <= 64, "a face's number fits the 6 bits of a glyph's key");

/*
 * A walk over the glyphs of a string in the order they stand from the left
 * (text_walk_begin): its runs and the one the walk is in, the next byte, and
 * the characters drawn together that were read last.  pen is where the runs
 * before the walk's place end, right where the next glyph of a right-to-left run ends,
 * and place where the glyph given last stands.
 */
struct text_walk {
	const char *string;
	size_t length;
	struct truetype_bidi_run runs[TRUETYPE_BIDI_RUNS];
	unsigned run_count;
	unsigned run;
	size_t index;
	uint32_t points[TRUETYPE_INDIC_GLYPHS];
	unsigned count;
	unsigned at;
	int inside;
	int pen;
	int right;
	int place;
};

static void text_walk_begin(struct text_walk *walk, const char *string, size_t length);
static const struct kl_glyph *text_walk_next(struct text_walk *walk, struct kl_text *text, unsigned pixels, int bold);
static int text_run_width(struct kl_text *text, const char *string, size_t length, const struct truetype_bidi_run *run, unsigned pixels, int bold);
static int text_run_place(struct kl_text *text, const char *string, size_t length, const struct truetype_bidi_run *run, size_t offset, unsigned pixels, int bold);
static unsigned text_next(const char *string, size_t length, size_t *index, uint32_t *points);
static int text_face_open(struct kl_text_face *face, const char *path);
static const struct kl_glyph *text_glyph(struct kl_text *text, uint32_t codepoint, unsigned pixels, int bold);
static struct kl_glyph *text_slot(struct kl_text *text, uint32_t key);
static int text_render(struct kl_text *text, int face_index, unsigned glyph_index, unsigned pixels, int bold, struct kl_glyph *glyph);
static int text_set_size(struct kl_text_face *face, unsigned pixels);
static const char *text_ellipsis(struct kl_text *text);
static void text_clear(struct kl_text *text);
static int text_render_color(struct kl_text *text, unsigned glyph_index, unsigned pixels, struct kl_glyph *glyph);
static int text_draw_scaled(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
static uint32_t text_tone(const char *string, size_t length, size_t start, size_t end, uint32_t mark);
static void text_raise(struct kl_text *text, int face_index, unsigned pixels, uint32_t mark, struct kl_glyph *glyph);
static unsigned text_script_find(struct kl_text *text, enum truetype_script script, uint32_t codepoint, int *face_index);
static int text_breaks_after(uint32_t codepoint, char next);

/*
 * The companions' files when a program names its own (kl_text_companions:
 * a host test with the tree's fonts); NULL for the installed ones.
 */
static const char *text_bold_path;
static const char *text_mono_path;

/*
 * Names the companions' files the fonts opened from now on use (KL_VERSION
 * 48): Mahora Bold and the monospaced fallback, for a program
 * that runs without the installed fonts (a host test drawing with the
 * tree's userland/desktop/fonts).  NULL keeps the installed one.  The
 * strings must last while fonts are opened.
 */
void
kl_text_companions(
	const char *bold,
	const char *mono)
{
	/* Kept for the next kl_text_open. */
	text_bold_path = bold;
	text_mono_path = mono;
}

/*
 * Opens the main font and, when a path is given and readable, the fallback.
 *
 * Returns 0, or an errno value when the main font cannot be used.
 */
int
kl_text_open(
	struct kl_text *text,
	const char *primary,
	const char *fallback)
{
	const char *bold;
	const char *mono;
	int error;

	/* Nothing is open yet. */
	memset(text, 0, sizeof(*text));

	/* The glyph cache. */
	text->cache = calloc(TEXT_CACHE_SIZE, sizeof(text->cache[0]));
	if (text->cache == NULL)
		return ENOMEM;
	text->cache_size = TEXT_CACHE_SIZE;

	/* The main font, which every string needs. */
	error = text_face_open(&text->faces[0], primary);
	if (error != 0) {
		kl_text_close(text);
		return error;
	}

	/* Its companions: Mahora Bold for its bold glyphs, the monospaced fallback for the signs it lacks, installed or named. */
	bold = KEILAND_FONT_BOLD;
	if (text_bold_path != NULL)
		bold = text_bold_path;
	mono = KEILAND_FONT_FALLBACK_MONO;
	if (text_mono_path != NULL)
		mono = text_mono_path;
	(void)truetype_open_companions(text->faces[0].face, bold, mono);

	/* One face so far (faces[0] = primary). */
	text->face_count = 1;

	/*
	 * Reserve faces[1] for the Japanese fallback (VL Gothic), faces[2]
	 * for the general fallback (Droid Sans), faces[3] for Emoji and the
	 * faces after it for the scripts' fonts.
	 * kl_text_open() may run before kl_tr_follow(), so VL Gothic is
	 * opened here if already "ja" or lazily in text_ensure_ja().
	 */
	if (fallback != NULL) {
		error = text_face_open(&text->faces[2], fallback);
		if (error == 0)
			text->face_count = 3;
		if (strcmp(kl_tr_language(), "ja") == 0) {
			text->ja_tried = 1;
			(void)text_face_open(&text->faces[1], KEILAND_DATADIR "/fonts/keiland-fallback-ja.ttf");
		}
	}

	/* Succeeded: text can be measured and drawn. */
	return 0;
}

/*
 * Closes the fonts and frees the glyph cache.
 */
void
kl_text_close(
	struct kl_text *text)
{
	int index;

	/* The cached glyphs and the cache. */
	if (text->cache != NULL)
		text_clear(text);
	free(text->cache);
	free(text->scratch);

	/* The faces, then the bytes they read. */
	for (index = 0; index < KL_TEXT_FACES; index++) {
		if (text->faces[index].face != NULL)
			truetype_close(text->faces[index].face);
		free(text->faces[index].data);
	}

	/* Nothing is open any more. */
	memset(text, 0, sizeof(*text));
}

/*
 * Reports the ascent, descent and line height of the main font at a size.
 */
void
kl_text_metrics(
	struct kl_text *text,
	unsigned pixels,
	struct kl_text_line *line)
{
	struct truetype_metrics metrics;
	int error;

	/* A guess from the size, when the font cannot say. */
	line->ascent = (int)(pixels * 4U / 5U);
	line->descent = (int)(pixels / 4U);
	line->height = (int)(pixels * 5U / 4U);

	/* The main font at that size. */
	error = text_set_size(&text->faces[0], pixels);
	if (error != 0)
		return;

	/* Its own measurements. */
	error = truetype_metrics(text->faces[0].face, &metrics);
	if (error != 0)
		return;

	/* Succeeded: the font's values (the font's descent is below zero; here it is a depth). */
	line->ascent = metrics.ascent;
	line->descent = -metrics.descent;
	line->height = metrics.line_height;
}

/*
 * Reports the baseline that centres capital letters of a size in a band
 * from top of a height (the eye centres text by its capitals, not by the
 * font's ascent, which leaves room for accents).
 */
int
kl_text_center(
	unsigned pixels,
	int top,
	int height)
{
	int capitals;

	/* A capital letter is about 0.72 of the size in the fonts used. */
	capitals = (int)((pixels * 72U + 50U) / 100U);

	/* Reports the baseline that puts the capitals in the middle. */
	return top + (height + capitals) / 2;
}

/*
 * Reports how wide a string (of a byte length) is at a size, in pixels.
 */
int
kl_text_width(
	struct kl_text *text,
	const char *string,
	size_t length,
	unsigned pixels,
	int bold)
{
	size_t end;
	int width;

	/* The advances of all its characters. */
	end = length;
	width = keiui_text_part(text, string, length, 0U, &end, pixels, bold);

	/* Reports their sum. */
	return width;
}

/*
 * Reports how wide the characters of a string from start to *end are, set as
 * they are in the whole string, and moves *end past the last of them when it
 * stood inside one drawn with the character before (a lam and an alef).
 */
int
keiui_text_part(
	struct kl_text *text,
	const char *string,
	size_t length,
	size_t start,
	size_t *end,
	unsigned pixels,
	int bold)
{
	const struct kl_glyph *glyph;
	uint32_t points[TRUETYPE_INDIC_GLYPHS];
	unsigned count;
	unsigned at;
	size_t index;
	int width;

	/* Each character's advance. */
	width = 0;
	index = start;
	while (index < *end) {
		count = text_next(string, length, &index, points);
		for (at = 0; at < count; at++) {
			glyph = text_glyph(text, points[at], pixels, bold);
			if (glyph != NULL)
				width += glyph->advance;
		}
	}

	/* Reports the sum of the advances, and where the last character ends. */
	*end = index;
	return width;
}

/*
 * Reports where a caret at a byte offset of a string stands, in pixels from
 * the left end the string is drawn from: at the end of the character before it
 * or the start of the one after it, whichever's run has the lower level (the
 * one before at equal levels).  Without right-to-left text it is the width of
 * the string before the offset.
 */
int
kl_text_place(
	struct kl_text *text,
	const char *string,
	size_t length,
	size_t offset,
	unsigned pixels,
	int bold)
{
	struct truetype_bidi_run runs[TRUETYPE_BIDI_RUNS];
	unsigned count;
	unsigned index;
	int levels[2];
	int places[2];
	int base;
	int pen;
	int width;

	/* A string drawn as it is written. */
	if (offset > length)
		offset = length;
	count = truetype_bidi_runs(string, length, runs, &base);
	if (count == 0U) {
		width = kl_text_width(text, string, offset, pixels, bold);
		return width;
	}

	/* Before the string and after it stands its direction: the left end and the right end, or the other way round. */
	width = kl_text_width(text, string, length, pixels, bold);
	levels[0] = base;
	levels[1] = base;
	places[0] = 0;
	places[1] = width;
	if (base != 0) {
		places[0] = width;
		places[1] = 0;
	}

	/* The runs of the characters before the offset and after it. */
	pen = 0;
	for (index = 0; index < count; index++) {
		if (runs[index].start < offset && offset <= runs[index].end) {
			levels[0] = runs[index].level;
			places[0] = pen + text_run_place(text, string, length, &runs[index], offset, pixels, bold);
		}

		/* The one after it. */
		if (runs[index].start <= offset && offset < runs[index].end) {
			levels[1] = runs[index].level;
			places[1] = pen + text_run_place(text, string, length, &runs[index], offset, pixels, bold);
		}
		pen += text_run_width(text, string, length, &runs[index], pixels, bold);
	}

	/* The side of the lower level. */
	if (levels[0] <= levels[1])
		return places[0];
	return places[1];
}

/*
 * Finds the parts of a drawn string that show its bytes from one offset to
 * another, such as a selection's grounds: one for a string without
 * right-to-left text, else one for each stretch they are drawn in, from the
 * left.  spans holds KL_TEXT_SPANS; the last takes what there is no room for.
 * Returns their count, 0 when nothing of the bytes shows.
 */
unsigned
kl_text_spans(
	struct kl_text *text,
	const char *string,
	size_t length,
	size_t from,
	size_t to,
	unsigned pixels,
	int bold,
	struct kl_text_span *spans)
{
	struct truetype_bidi_run runs[TRUETYPE_BIDI_RUNS];
	unsigned count;
	unsigned index;
	unsigned made;
	size_t start;
	size_t end;
	int base;
	int pen;
	int left;
	int right;

	/* A string drawn as it is written is one run. */
	if (to > length)
		to = length;
	count = truetype_bidi_runs(string, length, runs, &base);
	if (count == 0U) {
		spans[0].left = kl_text_width(text, string, from, pixels, bold);
		spans[0].right = kl_text_width(text, string, to, pixels, bold);
		if (spans[0].right <= spans[0].left)
			return 0U;
		return 1U;
	}

	/* What each run shows of them. */
	made = 0;
	pen = 0;
	for (index = 0; index < count; index++) {
		start = runs[index].start;
		end = runs[index].end;
		if (start < from)
			start = from;
		if (end > to)
			end = to;

		/* The part's two ends; in a right-to-left run its start is the right one. */
		left = 0;
		right = 0;
		if (start < end) {
			left = pen + text_run_place(text, string, length, &runs[index], start, pixels, bold);
			right = pen + text_run_place(text, string, length, &runs[index], end, pixels, bold);
		}
		pen += text_run_width(text, string, length, &runs[index], pixels, bold);
		if (left > right) {
			base = left;
			left = right;
			right = base;
		}
		if (left == right)
			continue;

		/* One beside the part before, or without room, goes on with it. */
		if (made > 0U && (spans[made - 1U].right == left || made == KL_TEXT_SPANS)) {
			spans[made - 1U].right = right;
			continue;
		}

		/* A part of its own. */
		spans[made].left = left;
		spans[made].right = right;
		made++;
	}

	/* Reports how many. */
	return made;
}

/*
 * Draws a string with its baseline at a height, and reports how far the
 * pen moved.  On a canvas of another scale the text is drawn at the
 * scale's size (KL_VERSION 112), and the distance is in the canvas's units.
 */
int
kl_text_draw(
	struct kl_text *text,
	struct kl_canvas *canvas,
	int x,
	int baseline,
	const char *string,
	size_t length,
	unsigned pixels,
	int bold,
	kl_color color)
{
	const struct kl_glyph *glyph;
	struct kl_image image;
	struct text_walk walk;
	int clip_top;
	int clip_bottom;
	int drawn;
	int top;
	int pen;

	/* A canvas of another scale has the text drawn at the scale's size. */
	if (canvas->scale != 0U && canvas->scale != KL_SCALE_BASE) {
		drawn = text_draw_scaled(text, canvas, x, baseline, string, length, pixels, bold, color);
		return drawn;
	}

	/* The rows being drawn (the canvas's clip). */
	clip_top = canvas->clip.y;
	clip_bottom = canvas->clip.y + canvas->clip.height;

	/* Each glyph where it stands, from the left. */
	text_walk_begin(&walk, string, length);
	for (;;) {
		glyph = text_walk_next(&walk, text, pixels, bold);
		if (glyph == NULL)
			break;

		/*
		 * A glyph above or below the rows being drawn is passed over
		 * (a frame of a few lit rows lays out every line of the window,
		 * and each glyph's drawing would find nothing to draw).
		 */
		top = baseline - glyph->top;
		if (top >= clip_bottom || top + glyph->height <= clip_top)
			continue;

		/* The glyph's coverage, in the color; a colour glyph in its own colours, as opaque as the color. */
		pen = x + walk.place;
		if (glyph->bitmap != NULL)
			kl_canvas_mask(canvas, pen + glyph->left, baseline - glyph->top, glyph->bitmap, glyph->width, glyph->height, (size_t)glyph->width, color);
		if (glyph->pixels != NULL) {
			image.pixels = glyph->pixels;
			image.width = glyph->width;
			image.height = glyph->height;
			image.stride = (size_t)glyph->width;
			kl_canvas_image(canvas, &image, (float)(pen + glyph->left), (float)(baseline - glyph->top), (float)glyph->width, (float)glyph->height, 0.0f,
					 (float)(color >> 24) / 255.0f);
		}
	}

	/* Reports how far the pen moved. */
	return walk.pen;
}

/*
 * Draws a string cut to a width (an ellipsis at the cut), and reports how
 * wide what was drawn is.
 */
int
kl_text_draw_fit(
	struct kl_text *text,
	struct kl_canvas *canvas,
	int x,
	int baseline,
	const char *string,
	unsigned pixels,
	int bold,
	int width,
	kl_color color)
{
	char fitted[1024];
	size_t length;
	int drawn;

	/* The string as much of it as fits. */
	length = kl_text_fit(text, string, pixels, bold, width, fitted, sizeof(fitted));

	/* Draws it. */
	drawn = kl_text_draw(text, canvas, x, baseline, fitted, length, pixels, bold, color);

	/* Reports its width. */
	return drawn;
}

/*
 * Copies as much of a string as fits a width into a buffer, with an
 * ellipsis when it was cut, and returns the copy's byte length.
 */
size_t
kl_text_fit(
	struct kl_text *text,
	const char *string,
	unsigned pixels,
	int bold,
	int width,
	char *out,
	size_t size)
{
	size_t length;
	size_t index;
	size_t start;
	size_t kept;
	size_t mark_length;
	const char *mark;
	uint32_t codepoint;
	int ellipsis;
	int joined;
	int used;
	int total;

	/* The string's length and whole width. */
	length = strlen(string);
	total = kl_text_width(text, string, length, pixels, bold);

	/* A string that fits (and fits the buffer) is copied as it is. */
	if (total <= width && length < size) {
		memcpy(out, string, length);
		out[length] = '\0';
		return length;
	}

	/* The ellipsis a font has (three dots when none does), and the characters that fit together with it. */
	mark = text_ellipsis(text);
	mark_length = strlen(mark);
	ellipsis = kl_text_width(text, mark, mark_length, pixels, bold);
	joined = 0;
	used = 0;
	kept = 0;
	index = 0;
	while (index < length) {
		/* A character and the signs drawn with it are kept or cut together. */
		start = index;
		codepoint = kl_utf8_next(string, length, &index);
		index = truetype_indic_signs(string, length, index);
		if (codepoint >= TEXT_ARABIC_FIRST && codepoint <= TEXT_ARABIC_LAST)
			joined = 1;
		used += keiui_text_part(text, string, length, start, &index, pixels, bold);

		/* The character that would cross the width is where the cut goes. */
		if (used + ellipsis > width)
			break;

		/* A character that does not fit the buffer with the ellipsis also ends it. */
		if (index + mark_length + 1U > size)
			break;
		kept = index;
	}

	/* The kept characters and the ellipsis. */
	memcpy(out, string, kept);
	memcpy(out + kept, mark, mark_length + 1U);

	/* An Arabic letter that no longer joins the one cut off may be wider: characters go until the string fits. */
	while (joined && kept > 0U) {
		total = kl_text_width(text, out, kept + mark_length, pixels, bold);
		if (total <= width)
			break;

		/* The last one goes, with every byte of it. */
		kept--;
		while (kept > 0U && ((unsigned char)out[kept] & 0xc0U) == 0x80U)
			kept--;
		memcpy(out + kept, mark, mark_length + 1U);
	}

	/* Reports the length of the cut string. */
	return kept + mark_length;
}

/*
 * Chooses the mark a cut string ends with: the ellipsis when a font has
 * it (the main one, its companion or the emoji one), three dots when none
 * does (the main font's missing-glyph box is never drawn for it).
 */
/* Lazily opens VL Gothic into faces[1] if ui.language became "ja" after kl_text_open(). */
static void
text_ensure_ja(
	struct kl_text *text)
{
	if (text->ja_tried || text->faces[2].face == NULL)
		return;
	if (strcmp(kl_tr_language(), "ja") != 0)
		return;
	text->ja_tried = 1;
	(void)text_face_open(&text->faces[1], KEILAND_DATADIR "/fonts/keiland-fallback-ja.ttf");
}

static const char *
text_ellipsis(
	struct kl_text *text)
{
	unsigned glyph_index;
	int index;

	text_ensure_ja(text);

	/* The main face and its fallbacks. */
	glyph_index = 0U;
	for (index = 0; index < TEXT_FACE_EMOJI && glyph_index == 0U; index++) {
		if (text->faces[index].face != NULL)
			glyph_index = truetype_glyph_index(text->faces[index].face, 0x2026U);
	}

	/* The emoji font, when it is open (it is not opened for this). */
	if (glyph_index == 0U && text->faces[TEXT_FACE_EMOJI].face != NULL)
		glyph_index = truetype_glyph_index(text->faces[TEXT_FACE_EMOJI].face, 0x2026U);

	/* The ellipsis when a font has it. */
	if (glyph_index != 0U)
		return TEXT_ELLIPSIS;

	/* Three dots otherwise. */
	return TEXT_ELLIPSIS_PLAIN;
}

/*
 * Reports whether a line may end after a character of Chinese or Japanese
 * with the byte next after it: before another character than ASCII's, a
 * letter, a digit, a space or an opening bracket, but not before other
 * punctuation, which stays with the character.
 */
static int
text_breaks_after(
	uint32_t codepoint,
	char next)
{
	unsigned char byte;

	/* The ideographs, the kana, their punctuation and the full-width forms. */
	if (!((codepoint >= 0x2e80U && codepoint <= 0x9fffU) ||
	      (codepoint >= 0xf900U && codepoint <= 0xfaffU) ||
	      (codepoint >= 0xff00U && codepoint <= 0xffefU) ||
	      (codepoint >= 0x20000U && codepoint <= 0x3ffffU)))
		return 0;

	/* What follows may start a line. */
	byte = (unsigned char)next;
	if (byte >= 0x80U || byte == ' ' || byte == '(')
		return 1;
	if ((byte >= '0' && byte <= '9') || (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z'))
		return 1;

	/* Other punctuation, or the text's end. */
	return 0;
}

/*
 * Finds where a string's first line ends when it is set in a width: after
 * the last space, dash, underscore or dot that fits, or after the last
 * character that fits when there is none (a Japanese full stop, small kana or
 * closing bracket takes the character before it along to the next line).
 * Chinese and Japanese are written without spaces, so a line also ends after
 * any of their characters: the last one that fits, when no space comes after
 * it.  A character and the Indic signs (truetype_indic_signs) after it stay on one
 * line.  Returns the byte length of the
 * first line (the whole string when it fits).
 */
size_t
kl_text_break(
	struct kl_text *text,
	const char *string,
	unsigned pixels,
	int bold,
	int width)
{
	uint32_t codepoint;
	size_t length;
	size_t index;
	size_t start;
	size_t fits;
	size_t breakable;
	size_t spaced;
	size_t wide;
	int breaks;
	int used;

	/* Each character, with its signs, until the width is crossed. */
	length = strlen(string);
	used = 0;
	fits = 0;
	breakable = 0;
	spaced = 0;
	wide = 0;
	index = 0;
	while (index < length) {
		start = index;
		codepoint = kl_utf8_next(string, length, &index);
		index = truetype_indic_signs(string, length, index);
		used += keiui_text_part(text, string, length, start, &index, pixels, bold);

		/* The first character past the width ends the line. */
		if (used > width)
			break;

		/* The line may end after this character, after a space it ends best, after another separator next best. */
		fits = index;
		if (codepoint == ' ') {
			spaced = index;
		} else if (codepoint == '-' || codepoint == '_' || codepoint == '.') {
			breakable = index;
		}

		/* After a character of Chinese or Japanese it may end too, when another follows. */
		if (index < length) {
			breaks = text_breaks_after(codepoint, string[index]);
			if (breaks)
				wide = index;
		}
	}

	/* The whole string fits. */
	if (index >= length && used <= width)
		return length;

	/* Chinese or Japanese after the last space and separator: the line ends in it, as full as it can be. */
	if (wide > spaced && wide > breakable && wide * 2U >= fits)
		return desktop_line_start_back(string, wide);

	/* A space that fits is the nicest place to break, unless it leaves almost nothing. */
	if (spaced > 0 && spaced * 2U >= fits)
		return spaced;

	/* Another separator is the next best. */
	if (breakable > 0 && breakable * 2U >= fits)
		return breakable;

	/* Otherwise after the last character that fits (at least one). */
	if (fits == 0) {
		index = 0;
		(void)kl_utf8_next(string, length, &index);
		index = truetype_indic_signs(string, length, index);
		(void)keiui_text_part(text, string, length, 0U, &index, pixels, bold);
		return index;
	}

	/* Reports the break after the last character that fits, a full stop or a small kana not left to start the next line. */
	return desktop_line_start_back(string, fits);
}

/*
 * Decodes the UTF-8 character at *index and moves *index past it.
 *
 * A byte that does not start a well-formed character is U+FFFD and is
 * skipped alone, so a broken file name still draws.
 */
uint32_t
kl_utf8_next(
	const char *string,
	size_t length,
	size_t *index)
{
	const unsigned char *bytes;
	uint32_t value;
	uint32_t minimum;
	unsigned first;
	unsigned count;
	unsigned position;

	/* The lead byte decides how many bytes follow. */
	bytes = (const unsigned char *)string;
	first = bytes[*index];
	if (first < 0x80U) {
		*index += 1U;
		return first;
	} else if (first >= 0xc2U && first < 0xe0U) {
		value = first & 0x1fU;
		count = 1U;
		minimum = 0x80U;
	} else if (first >= 0xe0U && first < 0xf0U) {
		value = first & 0x0fU;
		count = 2U;
		minimum = 0x800U;
	} else if (first >= 0xf0U && first < 0xf5U) {
		value = first & 0x07U;
		count = 3U;
		minimum = 0x10000U;
	} else {
		*index += 1U;
		return TEXT_REPLACEMENT;
	}

	/* A character cut off by the end of the string is not one. */
	if (*index + count >= length) {
		*index += 1U;
		return TEXT_REPLACEMENT;
	}

	/* Each continuation byte adds six bits. */
	for (position = 1U; position <= count; position++) {
		if ((bytes[*index + position] & 0xc0U) != 0x80U) {
			*index += 1U;
			return TEXT_REPLACEMENT;
		}

		/* The byte's six bits after those so far. */
		value = (value << 6) | (bytes[*index + position] & 0x3fU);
	}

	/* An overlong form or a surrogate is not a character. */
	if (value < minimum ||
	    (value >= 0xd800U &&
	     value < 0xe000U)) {
		*index += 1U;
		return TEXT_REPLACEMENT;
	}

	/* Succeeded: the character, and the index past it. */
	*index += count + 1U;
	return value;
}

/*
 * Reads the characters at *index of a UTF-8 string that are drawn together and
 * moves *index past them: one character, or a syllable of a script of India or
 * Sri Lanka whose vowel sign is drawn before its consonant.  Writes the code points to
 * draw, in the order drawn, to points (TRUETYPE_INDIC_GLYPHS long) and
 * returns their count, 0 for a mark of a direction, which is not seen.
 */
static unsigned
text_next(
	const char *string,
	size_t length,
	size_t *index,
	uint32_t *points)
{
	uint32_t characters[TRUETYPE_INDIC_READ];
	size_t ends[TRUETYPE_INDIC_READ];
	size_t at;
	size_t start;
	unsigned count;
	unsigned ordered;
	unsigned covered;

	/* One character; only a consonant of these scripts may start a syllable drawn in another order. */
	start = *index;
	characters[0] = kl_utf8_next(string, length, index);
	points[0] = characters[0];
	if (characters[0] >= 0x0e48U && characters[0] <= 0x0eccU)
		points[0] = text_tone(string, length, start, *index, characters[0]);
	if (characters[0] >= TEXT_ARABIC_FIRST && characters[0] <= TEXT_ARABIC_LAST)
		points[0] = truetype_arabic_form(string, length, start, index, characters[0]);
	if (characters[0] < TRUETYPE_INDIC_FIRST)
		return 1U;
	if (characters[0] == TEXT_MARK_LEFT || characters[0] == TEXT_MARK_RIGHT)
		return 0U;
	if (characters[0] > TRUETYPE_INDIC_LAST)
		return 1U;

	/* The ones after it, and where each ends. */
	at = *index;
	ends[0] = at;
	for (count = 1U; count < TRUETYPE_INDIC_READ; count++) {
		if (at >= length)
			break;
		characters[count] = kl_utf8_next(string, length, &at);
		ends[count] = at;
	}

	/* The order drawn, when a sign there goes first; the characters it stands for are then read. */
	ordered = truetype_indic_order(characters, count, points, &covered);
	if (ordered == 0U)
		return 1U;
	*index = ends[covered - 1U];
	return ordered;
}

/* Starts a walk over the glyphs of a string, in the order they stand from the left. */
static void
text_walk_begin(
	struct text_walk *walk,
	const char *string,
	size_t length)
{
	int base;

	/* The string's runs; one drawn as it is written is a run of its own. */
	memset(walk, 0, sizeof(*walk));
	walk->string = string;
	walk->length = length;
	walk->run_count = truetype_bidi_runs(string, length, walk->runs, &base);
	if (walk->run_count == 0U) {
		walk->runs[0].start = 0U;
		walk->runs[0].end = length;
		walk->runs[0].level = 0;
		walk->run_count = 1U;
	}

	/* The walk is at the first run's start. */
	walk->index = walk->runs[0].start;
}

/*
 * Gives the next glyph of a walk, NULL past the last, with where its pen stands
 * from the string's left end in walk->place.  A right-to-left run is gone over
 * in the order written, its pen moving left from its right end.
 */
static const struct kl_glyph *
text_walk_next(
	struct text_walk *walk,
	struct kl_text *text,
	unsigned pixels,
	int bold)
{
	const struct truetype_bidi_run *run;
	const struct kl_glyph *glyph;
	int turned;

	/* Each character until one has a glyph. */
	while (walk->run < walk->run_count) {
		run = &walk->runs[walk->run];
		turned = run->level & 1;

		/* The next characters drawn together are read once those before are drawn. */
		if (walk->at >= walk->count) {
			/* The run is over. */
			if (walk->index >= run->end) {
				walk->run++;
				walk->inside = 0;
				if (walk->run < walk->run_count)
					walk->index = walk->runs[walk->run].start;
				continue;
			}

			/* A right-to-left run starts at its right end. */
			if (turned && !walk->inside) {
				walk->inside = 1;
				walk->pen += text_run_width(text, walk->string, walk->length, run, pixels, bold);
				walk->right = walk->pen;
			}
			walk->count = text_next(walk->string, walk->length, &walk->index, walk->points);
			walk->at = 0;
			continue;
		}

		/* The glyph; read from the right, a bracket is its mirror image. */
		if (turned)
			walk->points[walk->at] = truetype_bidi_mirror(walk->points[walk->at]);
		glyph = text_glyph(text, walk->points[walk->at], pixels, bold);
		walk->at++;
		if (glyph == NULL)
			continue;

		/* Its place, and the pen past it. */
		if (turned) {
			walk->right -= glyph->advance;
			walk->place = walk->right;
		} else {
			walk->place = walk->pen;
			walk->pen += glyph->advance;
		}
		return glyph;
	}

	/* Every glyph was given. */
	return NULL;
}

/* Reports how wide a run of a string is. */
static int
text_run_width(
	struct kl_text *text,
	const char *string,
	size_t length,
	const struct truetype_bidi_run *run,
	unsigned pixels,
	int bold)
{
	size_t end;
	int width;

	/* Its characters, as they are set in the string. */
	end = run->end;
	width = keiui_text_part(text, string, length, run->start, &end, pixels, bold);
	return width;
}

/*
 * Reports where a byte offset in a run of a string stands from the run's left
 * end.  One inside characters of one glyph stands in the same part of it.
 */
static int
text_run_place(
	struct kl_text *text,
	const char *string,
	size_t length,
	const struct truetype_bidi_run *run,
	size_t offset,
	unsigned pixels,
	int bold)
{
	size_t start;
	size_t end;
	int width;
	int part;

	/* The characters before the offset. */
	width = 0;
	end = run->start;
	while (end < offset) {
		start = end;
		end = start + 1U;
		part = keiui_text_part(text, string, length, start, &end, pixels, bold);
		if (end > offset)
			part = part * (int)(offset - start) / (int)(end - start);
		width += part;
	}

	/* A right-to-left run starts at its right end. */
	if ((run->level & 1) != 0)
		width = text_run_width(text, string, length, run, pixels, bold) - width;
	return width;
}

/*
 * Gives the code point a mark of Thai or Lao is drawn by, which stands from
 * start to end of a UTF-8 string: a tone mark's raised one (TRUETYPE_RAISED)
 * where the characters beside it put a mark under it, else its own.
 */
static uint32_t
text_tone(
	const char *string,
	size_t length,
	size_t start,
	size_t end,
	uint32_t mark)
{
	uint32_t before;
	uint32_t after;
	size_t at;
	int raised;

	/* The character before it: every mark of the two scripts is three bytes long. */
	before = 0;
	if (start >= 3U) {
		at = start - 3U;
		before = kl_utf8_next(string, start, &at);
		if (at != start)
			before = 0;
	}

	/* The one after it. */
	after = 0;
	if (end < length)
		after = kl_utf8_next(string, length, &end);

	/* The two decide whether it is raised. */
	raised = truetype_tone_raised(before, mark, after);
	if (raised)
		return TRUETYPE_RAISED + mark;
	return mark;
}

/* Reads a font file into memory and opens its face. */
static int
text_face_open(
	struct kl_text_face *face,
	const char *path)
{
	struct stat status;
	ssize_t count;
	size_t done;
	int descriptor;
	int error;

	/* The file. */
	descriptor = open(path, O_RDONLY | O_BINARY);
	if (descriptor < 0)
		return errno;

	/* Its size, which must be sane for a font. */
	error = fstat(descriptor, &status);
	if (error != 0 ||
	    status.st_size <= 0 ||
	    (size_t)status.st_size > TEXT_FONT_MAX) {
		close(descriptor);
		return EINVAL;
	}

	/* A buffer for all of it, which the face keeps using. */
	face->size = (size_t)status.st_size;
	face->data = malloc(face->size);
	if (face->data == NULL) {
		close(descriptor);
		return ENOMEM;
	}

	/* Reads the whole file. */
	done = 0;
	while (done < face->size) {
		count = read(descriptor, (char *)face->data + done, face->size - done);
		if (count <= 0)
			break;
		done += (size_t)count;
	}

	/* The file is not needed once read. */
	close(descriptor);

	/* A short read leaves no usable font. */
	if (done != face->size) {
		free(face->data);
		face->data = NULL;
		return EIO;
	}

	/* The face over the bytes. */
	error = truetype_open(face->data, face->size, 0U, &face->face);
	if (error != 0) {
		free(face->data);
		face->data = NULL;
		face->face = NULL;
		return error;
	}

	/* Succeeded: no size is set yet. */
	face->pixels = 0U;
	return 0;
}

/* Finds a character's glyph at a size in the cache, drawing it the first time; NULL when it cannot be drawn. */
static const struct kl_glyph *
text_glyph(
	struct kl_text *text,
	uint32_t codepoint,
	unsigned pixels,
	int bold)
{
	struct kl_glyph *glyph;
	enum truetype_script script;
	unsigned letter;
	unsigned glyph_index;
	int face_index;
	uint32_t weight;
	uint32_t raised;
	uint32_t key;
	int index;
	int error;

	/* A raised tone mark is the mark's own glyph, standing higher. */
	raised = 0U;
	if (TRUETYPE_IS_RAISED(codepoint)) {
		raised = 1U;
		codepoint -= TRUETYPE_RAISED;
	}

	/* Sizes are kept within what the key holds (eight bits: a size of 64 units at 300 % and more). */
	if (pixels == 0U || pixels > TEXT_PIXELS_MAX)
		return NULL;

	/* A text that failed to open, or was closed, has no cache and no main face: nothing can be drawn (and no font may be opened into it). */
	if (text->cache == NULL || text->faces[0].face == NULL)
		return NULL;

	/* The main face, else its script's font, else the fallbacks; the main face's missing glyph when none has it. */
	text_ensure_ja(text);
	face_index = TEXT_FACE_MAIN;
	glyph_index = truetype_glyph_index(text->faces[TEXT_FACE_MAIN].face, codepoint);
	script = truetype_script_letter(text->faces[TEXT_FACE_MAIN].face, glyph_index, codepoint);
	letter = text_script_find(text, script, codepoint, &face_index);
	if (letter != 0U)
		glyph_index = letter;
	if (glyph_index == 0U)
		glyph_index = text_script_find(text, truetype_script_of(codepoint), codepoint, &face_index);

	/* The Japanese and the general fallback, in that order. */
	for (index = TEXT_FACE_JA; index < TEXT_FACE_EMOJI && glyph_index == 0U; index++) {
		if (text->faces[index].face == NULL)
			continue;
		glyph_index = truetype_glyph_index(text->faces[index].face, codepoint);
		if (glyph_index != 0U)
			face_index = index;
	}

	/* Neither has it: the emoji font, opened the first time (a program without one draws the main font's box). */
	if (glyph_index == 0U && !text->emoji_tried) {
		text->emoji_tried = 1;
		(void)text_face_open(&text->faces[TEXT_FACE_EMOJI], KEILAND_DATADIR "/fonts/keiland-emoji.ttf");
	}

	/* The emoji font's glyph, when it has the character. */
	if (glyph_index == 0U && text->faces[TEXT_FACE_EMOJI].face != NULL) {
		glyph_index = truetype_glyph_index(text->faces[TEXT_FACE_EMOJI].face, codepoint);
		if (glyph_index != 0U)
			face_index = TEXT_FACE_EMOJI;
	}

	/* A sign or a letter none of them has takes the one font that has it. */
	if (glyph_index == 0U)
		glyph_index = text_script_find(text, truetype_script_last(codepoint), codepoint, &face_index);

	/* The key: glyph (16 bits), size (8), face (6), weight (1) and whether it is raised (1); the size is never zero, so no key is the zero of an empty slot. */
	weight = 0U;
	if (bold != 0)
		weight = 1U;
	key = (glyph_index & 0xffffU) | ((uint32_t)pixels << 16) | ((uint32_t)face_index << 24) | (weight << 30) | (raised << 31);

	/* A glyph drawn before is in its slot. */
	glyph = text_slot(text, key);
	if (glyph->key == key)
		return glyph;

	/* A full cache is emptied first (the glyphs are drawn again as they are needed). */
	if (text->cache_used * 4U >= text->cache_size * 3U) {
		text_clear(text);
		glyph = text_slot(text, key);
	}

	/* Draws the glyph into the free slot. */
	error = text_render(text, face_index, glyph_index, pixels, bold, glyph);
	if (error != 0)
		return NULL;

	/* A raised mark clears the one under it. */
	if (raised != 0U)
		text_raise(text, face_index, pixels, codepoint, glyph);

	/* Succeeded: the slot holds the glyph from now on. */
	glyph->key = key;
	text->cache_used++;
	return glyph;
}

/*
 * Looks a character up in the face of a script's font, which opens the first
 * time one needs it.  Returns its glyph and names the face in *face_index,
 * or returns 0 with *face_index unchanged (also for TRUETYPE_SCRIPT_NONE).
 */
static unsigned
text_script_find(
	struct kl_text *text,
	enum truetype_script script,
	uint32_t codepoint,
	int *face_index)
{
	char path[sizeof(KEILAND_DATADIR) + 64U];
	unsigned glyph_index;
	uint64_t bit;
	int face;

	/* A character of no script with a font of its own. */
	if (script == TRUETYPE_SCRIPT_NONE)
		return 0U;

	/* The script's file is read once; a font that is not installed is not tried again. */
	face = TEXT_FACE_SCRIPT + (int)script - 1;
	bit = (uint64_t)1 << ((int)script - 1);
	if ((text->scripts_tried & bit) == 0U) {
		text->scripts_tried |= bit;
		(void)snprintf(path, sizeof(path), "%s/fonts/%s", KEILAND_DATADIR, truetype_script_font(script));
		(void)text_face_open(&text->faces[face], path);
	}

	/* Without the font, no character has a glyph there. */
	if (text->faces[face].face == NULL)
		return 0U;

	/* The character's glyph, and the face that has it. */
	glyph_index = truetype_glyph_index(text->faces[face].face, codepoint);
	if (glyph_index != 0U)
		*face_index = face;
	return glyph_index;
}

/* Finds the slot of a key: the one holding it, or the empty one where it would go. */
static struct kl_glyph *
text_slot(
	struct kl_text *text,
	uint32_t key)
{
	uint32_t hash;
	unsigned slot;

	/*
	 * The key's hash, every bit of the key mixed into the low ones the
	 * slot is taken from (the cache's size is a power of two): a hash that
	 * only multiplied left a glyph's sizes, weights and faces, which differ
	 * in the key's high bits, on one home slot, and the glyphs of a text,
	 * whose indexes follow one another, in one long run of slots that each
	 * lookup walked (a third of a hover frame's time).
	 */
	hash = key;
	hash ^= hash >> 16;
	hash *= 0x7feb352dU;
	hash ^= hash >> 15;
	hash *= 0x846ca68bU;
	hash ^= hash >> 16;

	/* Open addressing from the key's hash, the slots' count a power of two. */
	slot = hash & (text->cache_size - 1U);
	while (text->cache[slot].key != 0U && text->cache[slot].key != key)
		slot = (slot + 1U) & (text->cache_size - 1U);

	/* Reports that slot. */
	return &text->cache[slot];
}

/* Draws a glyph of a face at a size into a cache slot (from a widened outline when bold). */
static int
text_render(
	struct kl_text *text,
	int face_index,
	unsigned glyph_index,
	unsigned pixels,
	int bold,
	struct kl_glyph *glyph)
{
	struct kl_text_face *face;
	struct truetype_glyph metrics;
	size_t needed;
	uint8_t *grown;
	int error;
	int x;
	int y;
	int width;

	/* A colour glyph of the emoji font. */
	if (face_index == TEXT_FACE_EMOJI) {
		error = text_render_color(text, glyph_index, pixels, glyph);
		return error;
	}

	/* The face at the size. */
	face = &text->faces[face_index];
	error = text_set_size(face, pixels);
	if (error != 0)
		return error;

	/* The weight: a bold glyph is drawn from its outline widened. */
	error = truetype_set_bold(face->face, bold);
	if (error != 0)
		return error;

	/* How large the glyph is. */
	error = truetype_glyph_metrics(face->face, glyph_index, &metrics);
	if (error != 0)
		return error;

	/* A scratch bitmap large enough for it. */
	needed = (size_t)metrics.width * (size_t)metrics.height;
	if (needed > text->scratch_size) {
		grown = realloc(text->scratch, needed);
		if (grown == NULL)
			return ENOMEM;
		text->scratch = grown;
		text->scratch_size = needed;
	}

	/* The glyph's coverage, when it has any pixels. */
	if (needed != 0U) {
		error = truetype_render_glyph(face->face, glyph_index, &metrics, text->scratch, (size_t)metrics.width, needed);
		if (error != 0)
			return error;
	}

	/* The slot's measurements (a bold glyph's are its widened outline's). */
	width = (int)metrics.width;
	glyph->width = width;
	glyph->height = (int)metrics.height;
	glyph->left = metrics.left;
	glyph->top = metrics.top;
	glyph->advance = metrics.advance;
	glyph->bitmap = NULL;
	glyph->pixels = NULL;

	/* A blank glyph (a space) needs no bitmap. */
	if (needed == 0U)
		return 0;

	/* The slot's own bitmap. */
	glyph->bitmap = calloc((size_t)width * metrics.height, 1U);
	if (glyph->bitmap == NULL)
		return ENOMEM;

	/* The coverage copied. */
	for (y = 0; y < (int)metrics.height; y++) {
		for (x = 0; x < (int)metrics.width; x++) {
			glyph->bitmap[(size_t)y * (size_t)width + (size_t)x] = text->scratch[(size_t)y * metrics.width + (size_t)x];
		}
	}

	/* Succeeded: the glyph is in the slot. */
	return 0;
}

/*
 * Moves the glyph of a tone mark of Thai or Lao, just drawn with a face at a
 * size, up until its foot stands a little over the tallest vowel mark of its
 * script.  A font that draws it that high already leaves it where it is.
 */
static void
text_raise(
	struct kl_text *text,
	int face_index,
	unsigned pixels,
	uint32_t mark,
	struct kl_glyph *glyph)
{
	struct truetype_glyph vowel;
	unsigned index;
	int foot;
	int clear;
	int error;

	/* A picture of the emoji font is no mark. */
	if (face_index == TEXT_FACE_EMOJI || glyph->height <= 0)
		return;

	/* The vowel mark's box in the same face, which has its size and weight set. */
	index = truetype_glyph_index(text->faces[face_index].face, truetype_tone_vowel(mark));
	if (index == 0U)
		return;
	error = truetype_glyph_metrics(text->faces[face_index].face, index, &vowel);
	if (error != 0 || vowel.height == 0U)
		return;

	/* The foot belongs over the vowel's top by a thirteenth of the size, the room a Thai font leaves. */
	foot = glyph->top - glyph->height;
	clear = vowel.top + (int)((pixels * 2U + 13U) / 26U);
	if (foot < clear)
		glyph->top += clear - foot;
}

/* Sets a face's size when it is not set already. */
static int
text_set_size(
	struct kl_text_face *face,
	unsigned pixels)
{
	int error;

	/* The size set last is still in force. */
	if (face->pixels == pixels)
		return 0;

	/* The new size. */
	error = truetype_set_pixel_size(face->face, pixels);
	if (error != 0)
		return error;

	/* Succeeded: the face draws at this size. */
	face->pixels = pixels;
	return 0;
}

/* Empties the glyph cache. */
static void
text_clear(
	struct kl_text *text)
{
	unsigned slot;

	/* Every slot's bitmap (or colours) goes and the slot is empty. */
	for (slot = 0; slot < text->cache_size; slot++) {
		free(text->cache[slot].bitmap);
		free(text->cache[slot].pixels);
		memset(&text->cache[slot], 0, sizeof(text->cache[slot]));
	}

	/* No slot is used. */
	text->cache_used = 0;
}

/* Draws a colour glyph of the emoji font at a size into a cache slot (bold draws it as it is). */
static int
text_render_color(
	struct kl_text *text,
	unsigned glyph_index,
	unsigned pixels,
	struct kl_glyph *glyph)
{
	struct kl_color_image image;
	int error;

	/* The glyph's colours at the size (the face's size changes with it). */
	error = kl_color_glyph(text->faces[TEXT_FACE_EMOJI].face, glyph_index, pixels, &image);
	text->faces[TEXT_FACE_EMOJI].pixels = pixels;
	if (error != 0)
		return error;

	/* Succeeded: the slot holds the colours. */
	glyph->bitmap = NULL;
	glyph->pixels = image.pixels;
	glyph->width = image.width;
	glyph->height = image.height;
	glyph->left = image.left;
	glyph->top = image.top;
	glyph->advance = image.advance;
	return 0;
}

/*
 * Draws a string on a canvas of another scale: the glyphs at the size the
 * scale makes of the pixels asked for, from the pen and the baseline made
 * pixels, each glyph's advance its own at that size (the text as sharp and
 * as spaced as at the size).  Reports how far the pen moved, in the
 * canvas's units.
 */
static int
text_draw_scaled(
	struct kl_text *text,
	struct kl_canvas *canvas,
	int x,
	int baseline,
	const char *string,
	size_t length,
	unsigned pixels,
	int bold,
	kl_color color)
{
	const struct kl_glyph *glyph;
	struct kl_image image;
	struct text_walk walk;
	unsigned size;
	float factor;
	int clip_top;
	int clip_bottom;
	int origin;
	int line;
	int top;
	int pen;
	int moved;

	/* The size, the pen and the baseline in pixels, rounded to the nearest (the glyphs' cache keeps sizes to TEXT_PIXELS_MAX). */
	size = (pixels * canvas->scale + KL_SCALE_BASE / 2U) / KL_SCALE_BASE;
	if (size == 0U)
		size = 1U;
	if (size > TEXT_PIXELS_MAX)
		size = TEXT_PIXELS_MAX;
	factor = (float)canvas->scale / (float)KL_SCALE_BASE;
	origin = (int)floorf((float)x * factor + 0.5f);
	line = (int)floorf((float)baseline * factor + 0.5f);

	/* The rows being drawn (the canvas's clip, in pixels). */
	clip_top = canvas->clip.y;
	clip_bottom = canvas->clip.y + canvas->clip.height;

	/* Each glyph where it stands, from the left. */
	text_walk_begin(&walk, string, length);
	for (;;) {
		glyph = text_walk_next(&walk, text, size, bold);
		if (glyph == NULL)
			break;

		/* A glyph above or below the rows being drawn is passed over. */
		top = line - glyph->top;
		if (top >= clip_bottom || top + glyph->height <= clip_top)
			continue;

		/* The glyph's coverage in the color, a colour glyph in its own colours, in the canvas's pixels. */
		pen = origin + walk.place;
		if (glyph->bitmap != NULL)
			keiui_canvas_mask_pixels(canvas, pen + glyph->left, top, glyph->bitmap, glyph->width, glyph->height, (size_t)glyph->width, color);
		if (glyph->pixels != NULL) {
			image.pixels = glyph->pixels;
			image.width = glyph->width;
			image.height = glyph->height;
			image.stride = (size_t)glyph->width;
			keiui_canvas_image_pixels(canvas,
						  &image,
						  (float)(pen + glyph->left),
						  (float)top,
						  (float)glyph->width,
						  (float)glyph->height,
						  0.0f,
						  (float)(color >> 24) / 255.0f);
		}
	}

	/* Reports how far the pen moved, in units (rounded to the nearest). */
	moved = (int)floorf((float)walk.pen / factor + 0.5f);
	return moved;
}
