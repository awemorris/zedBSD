/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading a TrueType or CFF-based OpenType font and drawing its glyphs.
 *
 * This reads the tables a screen needs and no more: the character map, the
 * outlines, and the advance widths.  Hinting, kerning and layout are not
 * here; what is here is enough to put readable text on a display.  Colour
 * glyphs are found as the PNG images a colour emoji font stores
 * (truetype_color_glyph); decoding them is the caller's.
 *
 * A face is opened over memory the caller owns and keeps.  Nothing is copied
 * out of the file, so the memory must outlive the face.
 *
 * Sizes are in pixels per em.  A glyph is rendered into a caller-owned
 * 8-bit coverage bitmap: 0 is background and 255 is the glyph, with the
 * values between naming how much of the pixel the outline covers.  Whoever
 * draws decides what those mean in colour.
 */

#ifndef TRUETYPE_H
#define TRUETYPE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct truetype_face;

/*
 * The fonts of the characters a program's own fonts lack, one for a script
 * or for a set of signs.  A program opens one only when a character needs it
 * (truetype_script_of before its general fallbacks, truetype_script_last
 * after all its fonts) and finds its file with truetype_script_font.  A font
 * added here is added to TRUETYPE_SCRIPTS and to the library's list of
 * names; the programs size their faces by TRUETYPE_SCRIPTS.
 */
enum truetype_script {
	TRUETYPE_SCRIPT_NONE,
	/* The scripts looked in before the general fallbacks. */
	TRUETYPE_SCRIPT_ARABIC,
	TRUETYPE_SCRIPT_HEBREW,
	TRUETYPE_SCRIPT_THAI,
	TRUETYPE_SCRIPT_HANGUL,
	/* The signs and the other scripts looked in after every other font. */
	TRUETYPE_SCRIPT_SYMBOLS2,
	TRUETYPE_SCRIPT_SYMBOLS,
	TRUETYPE_SCRIPT_MATH,
	TRUETYPE_SCRIPT_LATIN,
	TRUETYPE_SCRIPT_YI,
	TRUETYPE_SCRIPT_KANNADA,
	TRUETYPE_SCRIPT_CANADIAN,
	TRUETYPE_SCRIPT_TIBETAN,
	TRUETYPE_SCRIPT_DEVANAGARI,
	TRUETYPE_SCRIPT_BENGALI,
	TRUETYPE_SCRIPT_ARMENIAN,
	TRUETYPE_SCRIPT_GEORGIAN,
	TRUETYPE_SCRIPT_ETHIOPIC,
	TRUETYPE_SCRIPT_LAO,
	TRUETYPE_SCRIPT_THAANA,
	TRUETYPE_SCRIPT_CHAM,
	TRUETYPE_SCRIPT_BATAK,
	TRUETYPE_SCRIPT_TAI_VIET,
	TRUETYPE_SCRIPT_TAI_LE,
	TRUETYPE_SCRIPT_VAI,
	TRUETYPE_SCRIPT_LINEAR_A,
	TRUETYPE_SCRIPT_TAGBANWA,
	TRUETYPE_SCRIPT_LEPCHA,
	TRUETYPE_SCRIPT_PAHLAVI,
	TRUETYPE_SCRIPT_BALINESE,
	TRUETYPE_SCRIPT_EGYPTIAN,
	TRUETYPE_SCRIPT_TAMIL,
	TRUETYPE_SCRIPT_TELUGU,
	TRUETYPE_SCRIPT_GUJARATI,
	TRUETYPE_SCRIPT_GURMUKHI,
	TRUETYPE_SCRIPT_MALAYALAM,
	TRUETYPE_SCRIPT_SINHALA,
	TRUETYPE_SCRIPT_ORIYA
};

/* How many scripts follow TRUETYPE_SCRIPT_NONE. */
#define TRUETYPE_SCRIPTS 37

/*
 * Where one glyph sits and how far the pen moves after it.
 *
 * left and top are the offset from the pen position to the top-left corner
 * of the bitmap, with y growing downward as a framebuffer does.  advance is
 * how far the pen moves, in whole pixels.
 */
struct truetype_glyph {
	unsigned width;
	unsigned height;
	int left;
	int top;
	int advance;
};

/*
 * The vertical measurements of a face at one size, in whole pixels.
 *
 * line_height is what a caller adds between baselines; it is the font's own
 * spacing, not the sum of ascent and descent.
 */
struct truetype_metrics {
	int ascent;
	int descent;
	int line_height;
};

/*
 * Opens a face over font data the caller owns.
 *
 * The data must remain readable and unchanged until the face is closed.
 * index selects a face inside a TrueType collection; it is zero for an
 * ordinary font file.  Returns zero, or an errno value.
 */
/*
 * The face's own vertical measures, in its design units (descent is
 * negative), and the size of its em in the same units.
 */
struct truetype_design_metrics {
	unsigned units_per_em;
	int ascent;
	int descent;
	int line_gap;
};

int truetype_open(const void *data, size_t size, unsigned index,
		  struct truetype_face **face);

void truetype_close(struct truetype_face *face);

/*
 * Chooses the size, in pixels per em.  Every later call reports and renders
 * at this size.  Returns zero, or an errno value.
 */
int truetype_set_pixel_size(struct truetype_face *face, unsigned pixels);

/*
 * Makes every later glyph bold (nonzero) or regular (0), for a face that
 * comes in one weight.  A bold glyph's outline is widened as a
 * vector before it is drawn -- its strokes thicker across by a
 * twenty-second of the size and up and down by less, the way a bold
 * face's are -- and its advance grows by the widening, rounded to whole
 * pixels.
 * Returns zero, or an errno value.
 */
int truetype_set_bold(struct truetype_face *face, int bold);

/*
 * Slants every later glyph the face measures or draws in pixels: a point
 * moves right by slant times its height over the baseline (the tangent of
 * the angle; 0 for upright glyphs, as a face opens).  A family that comes
 * without an italic takes its oblique from here.  The advance, and what is
 * given in design units, stay as they are.
 * Returns zero, or EINVAL for a missing face or a slant beyond one.
 */
int truetype_set_slant(struct truetype_face *face, float slant);

/*
 * Moves every later glyph the face measures or draws in pixels right by
 * shift pixels (0 to below 1; 0 as a face opens), after it is widened and
 * slanted.  The advance, and what is given in design units, stay as they are.
 * Returns zero, or EINVAL for a missing face or a shift outside the range.
 */
int truetype_set_shift(struct truetype_face *face, float shift);
/*
 * Opens a face's companions, the files a desktop installs
 * beside its font: bold_path holds the face's own glyphs, in the same
 * order, in a bold weight, and draws them while the face is bold (instead
 * of widening them); next_path is a face that draws the characters this
 * one lacks.  truetype_glyph_index numbers the next face's glyphs after
 * the face's own, and every call given such a number draws from it at the
 * face's size and weight (the calls in design units scale its units to the
 * face's em).  The face's vertical measures stay its own.  Either path may
 * be NULL, and a file that cannot be read, or a bold face of other glyphs,
 * is left out.  The companions close with the face.  Returns zero, or
 * EINVAL for no face or one that has companions already.
 */
int truetype_open_companions(struct truetype_face *face,
			     const char *bold_path, const char *next_path);
/*
 * Tells whether a glyph is drawn from the face's bold companion while the
 * face is bold (1), so that a caller widening bold glyphs itself leaves it
 * as it is, or not (0).
 */
int truetype_glyph_bold_face(const struct truetype_face *face, unsigned glyph);

int truetype_metrics(const struct truetype_face *face,
		     struct truetype_metrics *metrics);

/*
 * Finds the glyph a character is drawn with.  Returns zero when the face has
 * no glyph for it, which is glyph zero: the shape a font shows for what it
 * cannot draw.
 */
unsigned truetype_glyph_index(const struct truetype_face *face,
			      uint32_t codepoint);

/*
 * Reports where a glyph sits without drawing it, so that a caller can
 * measure a line or allocate a bitmap.  Returns zero, or an errno value.
 */
int truetype_glyph_metrics(struct truetype_face *face, unsigned glyph,
			   struct truetype_glyph *metrics);

/*
 * Draws one glyph into an 8-bit coverage bitmap.
 *
 * The bitmap is written in full, including the background, and metrics is
 * filled in with the box that was drawn.
 *
 * size is how many bytes the bitmap holds.  It is a parameter, rather than
 * something the caller is trusted to have worked out, because the size a
 * glyph needs is only known once the font has been read -- and the font
 * came from somewhere else.  A glyph that does not fit reports EINVAL and
 * draws nothing; metrics still says how big it would have been, so that a
 * caller can allocate and ask again.  truetype_glyph_metrics() answers the
 * same question without drawing.
 *
 * Returns zero, or an errno value.
 */
int truetype_render_glyph(struct truetype_face *face, unsigned glyph,
			  struct truetype_glyph *metrics,
			  uint8_t *bitmap, size_t stride, size_t size);

/*
 * Reports the face's design measures (the units a fractional-size layout
 * scales itself).
 */
int truetype_design_metrics(const struct truetype_face *face,
			    struct truetype_design_metrics *metrics);

/*
 * Reports a glyph's advance width in design units.
 */
int truetype_glyph_design_advance(const struct truetype_face *face,
				  unsigned glyph, int *advance);

/*
 * One point of a glyph's outline, in design units with y growing upward.
 *
 * on_curve is 1 for a point the outline passes through and 0 for the
 * control point of a quadratic curve.  Two control points in a row imply an
 * on-curve point halfway between them, exactly as the glyf table stores it.
 * The coordinates are whole numbers for a simple glyph; a scaled or rotated
 * component of a composite glyph can make them fractional.  A CFF glyph's
 * cubic curves are given as quadratic ones, whose points are fractional.
 */
struct truetype_outline_point {
	float x;
	float y;
	unsigned on_curve;
};

/*
 * One glyph's outline, as TrueType quadratic contours in design units.
 *
 * The caller supplies the two arrays and their capacities.  contour_ends[i]
 * is the index of the last point of contour i, so contour i runs from the
 * point after contour_ends[i - 1] (or point 0) to contour_ends[i] and closes
 * back to its first point.
 *
 * advance and left_side_bearing come from hmtx; x_min to y_max are the box
 * the glyf entry records; a CFF glyph records none, and has the box of its
 * points.  A glyph with no outline, such as a space, reports no contours and
 * a zero box.
 */
struct truetype_glyph_outline {
	struct truetype_outline_point *points;
	unsigned point_capacity;
	unsigned point_count;
	unsigned *contour_ends;
	unsigned contour_capacity;
	unsigned contour_count;
	int advance;
	int left_side_bearing;
	int x_min;
	int y_min;
	int x_max;
	int y_max;
};

/*
 * Reads one glyph's contours out of glyf or CFF, in design units.
 *
 * A composite glyph is flattened: each component's contours are appended
 * with the component's offset and scale or matrix applied.  Hinting
 * instructions and stem hints are ignored.
 *
 * When the arrays are too small, ENOSPC is returned and point_count and
 * contour_count still say how many the glyph needs, so that a caller can
 * allocate and ask again.  Returns zero, or an errno value.
 */
int truetype_glyph_outline(const struct truetype_face *face, unsigned glyph,
			   struct truetype_glyph_outline *outline);

/*
 * Opens a face embedded in a document.
 *
 * It differs from truetype_open() only in that a face without a cmap, or
 * without a Unicode subtable this reader chooses, still opens: a font a
 * document carries is often addressed by glyph number.  For such a face
 * truetype_glyph_index() finds nothing.  Returns zero, or an errno value.
 */
int truetype_open_embedded(const void *data, size_t size,
			   struct truetype_face **face);

/*
 * A colour glyph kept as a bitmap (the CBDT and CBLC tables of a colour
 * emoji font): its image as the PNG file the font stores
 * (inside the font's memory; the caller decodes it), the image's size in
 * pixels, where its top-left corner sits from the pen (left, and top up
 * from the baseline) and how far the pen moves, all at the size of the
 * font's strike, ppem pixels per em.  A caller drawing at another size
 * scales them by its size over ppem.
 */
struct truetype_color_glyph {
	const uint8_t *png;
	size_t png_size;
	unsigned width;
	unsigned height;
	int left;
	int top;
	int advance;
	unsigned ppem;
};

/*
 * Finds a glyph's colour image at the strike nearest the face's pixel
 * size (the smallest at least as large, else the largest).  Returns 0,
 * ENOENT when the face or the glyph has none, or EINVAL for a damaged
 * table.
 */
int truetype_color_glyph(const struct truetype_face *face, unsigned glyph,
			 struct truetype_color_glyph *out);

/*
 * Looks a code up in the cmap subtable of one platform and encoding, such
 * as the Windows symbol map (3, 0) or the Macintosh Roman map (1, 0).
 * Formats 0, 4, 6 and 12 are read.  Returns ENOENT when the face has no
 * such subtable; otherwise zero, with *glyph the glyph or 0 for a code the
 * subtable does not map.
 */
int truetype_cmap_lookup(const struct truetype_face *face, unsigned platform,
			 unsigned encoding, uint32_t code, unsigned *glyph);

/*
 * The script of a code point whose font is looked in before the general
 * fallbacks (Arabic, Hebrew, Thai, Hangul), or TRUETYPE_SCRIPT_NONE.
 */
enum truetype_script truetype_script_of(uint32_t code_point);

/*
 * The font of signs or of another script that has a code point, looked in
 * after every other font, or TRUETYPE_SCRIPT_NONE when none of them has it.
 */
enum truetype_script truetype_script_last(uint32_t code_point);

/*
 * The script whose font draws a Latin, Greek or Cyrillic letter that a face
 * has only from its next companion (truetype_open_companions): glyph is what
 * truetype_glyph_index gave for the code point.  The companion of the
 * desktop's font is monospaced, so a caller looks in that font and keeps the
 * companion's glyph when it has none.  TRUETYPE_SCRIPT_NONE for the face's own
 * glyph, for a face without a next companion, for a monospaced face, whose
 * letters stay as wide as its others, and for other characters.
 */
enum truetype_script truetype_script_letter(const struct truetype_face *face, unsigned glyph, uint32_t code_point);

/*
 * The file name of a script's font in the desktop's font directory, or NULL
 * for TRUETYPE_SCRIPT_NONE.  A font that is not installed is left out.
 */
const char *truetype_script_font(enum truetype_script script);

/* The most characters truetype_indic_order looks at, and the most code points it gives to draw. */
#define TRUETYPE_INDIC_READ	3U
#define TRUETYPE_INDIC_GLYPHS	4U

/* The first and last consonants truetype_indic_order starts at, and the last sign of their scripts. */
#define TRUETYPE_INDIC_FIRST	0x0915U
#define TRUETYPE_INDIC_LAST	0x0dc6U
#define TRUETYPE_INDIC_END	0x0df3U

/*
 * The order in which the scripts of India and Sri Lanka draw the characters at
 * a place of a text, when a vowel sign there is drawn before its consonant: writes to
 * order (TRUETYPE_INDIC_GLYPHS long) the code points to draw for the count
 * characters from that place, the first *covered of which they stand for, and
 * returns how many code points; 0, writing nothing, when no reordering starts
 * there (indic.c).
 */
unsigned truetype_indic_order(const uint32_t *code_points, unsigned count, uint32_t *order, unsigned *covered);

/*
 * How many more glyphs than one a code point can add to a text drawn in that
 * order (a vowel sign drawn on both sides of its consonant adds one or two).
 */
unsigned truetype_indic_extra(uint32_t code_point);

/* The most signs truetype_indic_signs passes over. */
#define TRUETYPE_INDIC_SIGNS	8U

/*
 * Finds where the signs of these scripts that start at offset of a UTF-8 text
 * of length bytes end (offset when none does).  A line is not broken
 * between a character and the signs after it (indic.c).
 */
size_t truetype_indic_signs(const char *text, size_t length, size_t offset);

/*
 * The code point a raised tone mark of Thai or Lao is known by between the
 * walk over a text and the drawing of its glyph: TRUETYPE_RAISED + the mark.
 * These fall among the surrogates, which are no characters.
 */
#define TRUETYPE_RAISED		0xd000U
#define TRUETYPE_IS_RAISED(code_point) \
	((code_point) >= TRUETYPE_RAISED + 0x0e48U && (code_point) <= TRUETYPE_RAISED + 0x0eccU)

/*
 * Tells whether a tone mark of Thai or Lao is drawn raised over another mark:
 * the code points before and after it in its text decide (0 at an end of the
 * text) (indic.c).
 */
int truetype_tone_raised(uint32_t before, uint32_t mark, uint32_t after);

/*
 * The vowel mark a raised tone mark has to clear, the tallest of its script:
 * the glyph is moved up until its foot is a little over that one's top
 * (indic.c).
 */
uint32_t truetype_tone_vowel(uint32_t mark);

/* The most runs truetype_bidi_runs gives a line. */
#define TRUETYPE_BIDI_RUNS	64U

/*
 * A stretch of a line's bytes drawn at one level: at an odd one its characters
 * follow one another from its right, else from its left.
 */
struct truetype_bidi_run {
	size_t start;
	size_t end;
	int level;
};

/*
 * Puts a line of UTF-8 text in the order it is drawn: writes its runs, from
 * the left, to runs (TRUETYPE_BIDI_RUNS long) and the level of its direction (0
 * left-to-right, 1 right-to-left, by its first strong character) to *base,
 * and returns how many; 0, writing no run, for a line without right-to-left
 * text, which is drawn as it is written (bidi.c).
 */
unsigned truetype_bidi_runs(const char *text, size_t length, struct truetype_bidi_run *runs, int *base);

/* The character that draws one at an odd level: a bracket's mirror image, or the character itself (bidi.c). */
uint32_t truetype_bidi_mirror(uint32_t code_point);

/*
 * The code point that draws the character code_point of a UTF-8 text, which
 * stands from start to *end: the presentation form its neighbours give an
 * Arabic letter, or the character itself.  A lam with the alef right after it
 * is one form, and *end moves past the alef (arabic.c).
 */
uint32_t truetype_arabic_form(const char *text, size_t length, size_t start, size_t *end, uint32_t code_point);

/*
 * One axis of a variable font (the fvar table): its tag, the four letters
 * in one 32-bit number with the first letter highest ('wght' is
 * 0x77676874), and its range and default in user units.
 */
struct truetype_axis {
	uint32_t tag;
	float minimum;
	float normal;
	float maximum;
};

/*
 * Finds one variation axis of a face.  Returns zero, ENOENT when the face
 * has no such axis (or is not a variable font), or EINVAL.
 */
int truetype_find_axis(const struct truetype_face *face, uint32_t tag,
		       struct truetype_axis *axis);

/*
 * Chooses the value of one variation axis, clamped to its range.  Every
 * glyph read later is the instance so chosen (its outlines and advances).
 *
 * Call it just after the face is opened, before any other thread uses the
 * face: it changes what the face holds.  A face it is never called on
 * reads at the font's default instance.  The companions of a face are not
 * changed.  Returns zero, ENOENT for an axis the face lacks, ENOTSUP for
 * CFF outlines, ENOMEM or EINVAL.
 */
int truetype_set_axis(struct truetype_face *face, uint32_t tag, float value);

/*
 * The normalized value (-1 to 1, 2.14 fixed point) of the axis at a place of
 * the fvar table, at the instance the face is at (what the conditions of a
 * font's feature variations are compared with).  Returns zero, ENOENT when
 * the face has no axis there, or EINVAL.
 */
int truetype_axis_coordinate(const struct truetype_face *face, unsigned index,
			     int *coordinate);

#ifdef __cplusplus
}
#endif

#endif
