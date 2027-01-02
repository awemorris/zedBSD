/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text drawn from TrueType fonts, part of <keiland/keiland.h>.
 */

#ifndef KEILAND_TEXT_H
#define KEILAND_TEXT_H

#include <stddef.h>
#include <stdint.h>
#include <keiland/keiland_canvas.h>

#ifdef __cplusplus
extern "C" {
#endif

struct truetype_face;

/*
 * How many fonts the text draws from: the main one, the Japanese fallback, a
 * fallback, the colour emoji font (KL_TEXT_EMOJI, opened the first time a
 * character neither of the others has is drawn), and since KL_VERSION 127 the
 * fonts of other scripts and of signs (libtruetype's enum truetype_script,
 * each opened the first time a character needs it).  It has room to spare,
 * so that one more font does not change struct kl_text again.
 */
#define KL_TEXT_FACES		48
#define KL_TEXT_EMOJI		"/usr/share/fonts/keiland-emoji.ttf"

/*
 * One glyph drawn at one size, kept for the next time.
 *
 * key is zero for an empty slot; the bitmap is the glyph's coverage, or
 * pixels its colour (premultiplied 0xAARRGGBB, a colour emoji) with bitmap
 * NULL.
 */
struct kl_glyph {
	uint32_t key;
	int width;
	int height;
	int left;
	int top;
	int advance;
	uint8_t *bitmap;
	uint32_t *pixels;
};

/*
 * One font file: its bytes (kept for the face) and the face.
 */
struct kl_text_face {
	void *data;
	size_t size;
	struct truetype_face *face;
	unsigned pixels;
};

/*
 * The text of the window: the fonts and every glyph drawn so far.
 *
 * One lives for the whole program.  The cache is emptied when it fills up,
 * which only costs drawing the glyphs again.  emoji_tried says the emoji font
 * (faces[3]) was looked for, and scripts_tried which scripts' fonts were
 * (bit enum truetype_script - 1).
 */
struct kl_text {
	struct kl_text_face faces[KL_TEXT_FACES];
	int face_count;
	int ja_tried;
	int emoji_tried;
	uint64_t scripts_tried;
	struct kl_glyph *cache;
	unsigned cache_size;
	unsigned cache_used;
	uint8_t *scratch;
	size_t scratch_size;
};

/*
 * The vertical measurements of text at one size, in pixels.
 */
struct kl_text_line {
	int ascent;
	int descent;
	int height;
};

/* The most parts kl_text_spans gives (KL_VERSION 144). */
#define KL_TEXT_SPANS		16U

/*
 * A part of a drawn string: its left and right ends, in pixels from the left
 * end the string is drawn from (KL_VERSION 144).
 */
struct kl_text_span {
	int left;
	int right;
};

/* The text (text.c). */
/* A text that failed to open (or was closed) stays usable: every string has width 0 and draws nothing, kl_text_metrics gives an estimate from the size, and kl_text_close may be called again. */
int kl_text_open(struct kl_text *text, const char *primary, const char *fallback);
/* KL_VERSION 48: the companions' files for fonts opened from now on (a host test with the tree's fonts); NULL: the installed ones. */
void kl_text_companions(const char *bold, const char *mono);
void kl_text_close(struct kl_text *text);
void kl_text_metrics(struct kl_text *text, unsigned pixels, struct kl_text_line *line);
int kl_text_center(unsigned pixels, int top, int height);
int kl_text_width(struct kl_text *text, const char *string, size_t length, unsigned pixels, int bold);
int kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
size_t kl_text_fit(struct kl_text *text, const char *string, unsigned pixels, int bold, int width, char *out, size_t size);
size_t kl_text_break(struct kl_text *text, const char *string, unsigned pixels, int bold, int width);
/*
 * KL_VERSION 144: a string with Hebrew or Arabic text is drawn in the order it
 * is read, so the width of its start is not where the rest stands.
 * kl_text_place says where a caret at a byte offset of the string stands, and
 * kl_text_spans finds the parts that show its bytes from one offset to another
 * (at most KL_TEXT_SPANS, from the left; their count is returned).
 */
int kl_text_place(struct kl_text *text, const char *string, size_t length, size_t offset, unsigned pixels, int bold);
unsigned kl_text_spans(struct kl_text *text, const char *string, size_t length, size_t from, size_t to, unsigned pixels, int bold, struct kl_text_span *spans);
uint32_t kl_utf8_next(const char *string, size_t length, size_t *index);

#ifdef __cplusplus
}
#endif

#endif
