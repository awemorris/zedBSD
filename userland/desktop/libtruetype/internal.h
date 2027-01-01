/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the TrueType reader shares between its files.
 *
 * Nothing here is public.  The face holds pointers into the caller's font
 * data, which is why that memory must outlive it.
 */

#ifndef LIBTRUETYPE_INTERNAL_H
#define LIBTRUETYPE_INTERNAL_H

#include <truetype/truetype.h>

#include <stddef.h>
#include <stdint.h>

/* Builds the four-byte tag a table directory entry is named by. */
#define TRUETYPE_TAG(a, b, c, d)					\
	(((uint32_t)(unsigned char)(a) << 24) |				\
	 ((uint32_t)(unsigned char)(b) << 16) |				\
	 ((uint32_t)(unsigned char)(c) << 8) |				\
	 (uint32_t)(unsigned char)(d))

/*
 * A size beyond this is refused rather than allocated for.  A glyph at
 * 1024 pixels per em needs a megabyte of coverage; a caller asking for more
 * has lost track of its units.
 */
#define TRUETYPE_PIXELS_MAX	1024U

/*
 * The widest and tallest box one glyph may have, in pixels.  A glyph may reach
 * past its em, so the box is allowed twice the largest size.  The rasteriser
 * keeps one row of coverage this wide, so both take their bound from here.
 */
#define TRUETYPE_BOX_MAX	(TRUETYPE_PIXELS_MAX * 2U)

/* How deep a composite glyph may nest before it is called a loop. */
#define TRUETYPE_COMPOSITE_DEPTH 8U

/*
 * The most points one outline read as vectors may have.
 *
 * A composite can name the same large component many times over and nest
 * that eight deep, and a CFF charstring can call a subroutine over and
 * over, so without a bound a small font could ask for an outline of
 * billions of points.  No real glyph comes near this.
 */
#define CONTOUR_POINTS_MAX	65536U

/* How many points and contours one glyph may have when it is drawn as a bitmap. */
#define TRUETYPE_POINTS_MAX	4096U
#define TRUETYPE_CONTOURS_MAX	256U

/*
 * Anti-aliasing samples each pixel row this many times.  The coverage of a
 * pixel is how many of its sample rows the outline covers, times how much of
 * the row it covers horizontally.
 */
#define TRUETYPE_SAMPLES	4U

/*
 * The most work one walk of a glyph and its components may spend applying
 * gvar, counted in glyphs, point numbers, points and axes visited.  A real
 * glyph spends a few thousand; past the bound the glyph in hand and those
 * still to be read keep their default shapes (a composite's earlier
 * components stay varied), so a damaged font cannot stall a reader.
 */
#define TRUETYPE_VARY_WORK_MAX	(1UL << 20)

/* One point of an outline, in font units scaled to the chosen size. */
struct truetype_point {
	float x;
	float y;
	unsigned on_curve;
};

/* One glyph's outline, gathered before it is drawn. */
struct truetype_outline {
	struct truetype_point points[TRUETYPE_POINTS_MAX];
	unsigned ends[TRUETYPE_CONTOURS_MAX];
	unsigned point_count;
	unsigned contour_count;
};

/*
 * An INDEX of a CFF table: count objects, whose offsets (offset_size bytes
 * each) count from the byte before base, so that the first object's offset
 * is 1.
 */
struct truetype_cff_index {
	const uint8_t *offsets;
	const uint8_t *base;
	uint32_t count;
	uint32_t offset_size;
	uint32_t data_size;
};

/*
 * What the glyphs of one font DICT are drawn with: the local subroutines,
 * and the matrix from the charstrings' units to the face's design units.
 */
struct truetype_cff_private {
	struct truetype_cff_index subrs;
	double matrix[6];
};

/*
 * A face's CFF table, checked: it points into the face's data.
 *
 * It is made by truetype_cff_open() and written no more afterwards, so
 * any number of threads may read it.
 */
struct truetype_cff {
	const uint8_t *data;
	uint32_t size;
	struct truetype_cff_index charstrings;
	struct truetype_cff_index globals;
	struct truetype_cff_private *privates;
	uint32_t private_count;

	/* How far, in design units, the quadratic pieces of a curve may stray from it. */
	double tolerance;

	/* The FDSelect after its format byte (NULL: every glyph is of the first font DICT), and how many ranges format 3 has. */
	const uint8_t *select;
	unsigned select_format;
	uint32_t select_ranges;
};

/*
 * The instance of a variable font a face was set to (variation.c): one
 * block the face owns, written only by truetype_set_axis().
 */
struct truetype_variation;

/*
 * A mark drawn moved back over the character before it, for a font that
 * leaves that to its layout tables (design.c): its glyph, and how far back it
 * goes, in design units.
 */
struct truetype_mark_back {
	unsigned glyph;
	float back;
};

/* The most marks of a face that are moved back. */
#define TRUETYPE_MARKS_BACK	11U

struct truetype_face {
	const uint8_t *data;
	size_t size;
	const uint8_t *directory;
	unsigned table_count;

	/* head */
	uint16_t units_per_em;
	unsigned long_loca;

	/* maxp */
	uint16_t glyph_count;

	/* hhea */
	int16_t ascent;
	int16_t descent;
	int16_t line_gap;
	uint16_t hmetric_count;

	/* The tables the outlines and the character map are read from. */
	const uint8_t *hmtx;
	uint32_t hmtx_size;
	const uint8_t *loca;
	uint32_t loca_size;
	const uint8_t *glyf;
	uint32_t glyf_size;
	const uint8_t *cmap;
	uint32_t cmap_size;

	/* The CFF outlines of an "OTTO" font, read instead of loca and glyf; NULL for a glyf face. */
	struct truetype_cff *cff;

	/* The instance truetype_set_axis() chose; NULL at the default one. */
	struct truetype_variation *variation;

	/* The colour bitmaps (CBLC's index and CBDT's images); NULL in a face without them. */
	const uint8_t *cblc;
	uint32_t cblc_size;
	const uint8_t *cbdt;
	uint32_t cbdt_size;

	/* The chosen cmap subtable, and which format it is. */
	const uint8_t *cmap_subtable;
	uint32_t cmap_subtable_size;
	unsigned cmap_format;

	/* The marks drawn moved back (truetype_marks_find); none in most faces. */
	struct truetype_mark_back marks_back[TRUETYPE_MARKS_BACK];
	unsigned mark_back_count;

	unsigned pixels;

	/* Whether the outlines are made bold (truetype_set_bold): widened as vectors before they are drawn. */
	unsigned bold;

	/* How far a point moves right for each pixel over the baseline (truetype_set_slant). */
	float slant;

	/* How far every point moves right, in pixels below one (truetype_set_shift). */
	float shift;

	/*
	 * The companions (companion.c): the face of the same
	 * glyphs in a bold weight, which draws them while the face is bold;
	 * the face that draws the characters this one lacks, its glyphs
	 * numbered after this face's own; and the file's bytes a companion
	 * read itself, freed when it closes.  NULL for none.
	 */
	struct truetype_face *bold_face;
	struct truetype_face *next;
	void *owned;
};

uint16_t truetype_u16(const uint8_t *bytes);
int16_t truetype_s16(const uint8_t *bytes);
uint32_t truetype_u32(const uint8_t *bytes);

int truetype_cmap_select(struct truetype_face *face);

/*
 * The marks of a face that are drawn moved back over the character before
 * them (design.c): finds them when a face is opened, and tells how far back a
 * glyph goes, in design units (0 for any other glyph).
 */
void truetype_marks_find(struct truetype_face *face);
float truetype_mark_back(const struct truetype_face *face, unsigned glyph);

/* Reads a glyph's left side bearing out of hmtx (contour.c). */
int truetype_side_bearing(const struct truetype_face *face, unsigned glyph,
			  int *bearing);

/*
 * Finds a table of the face's directory, checked to lie inside the file
 * (face.c): ENOENT when the font has none, EINVAL when it does not fit.
 */
int truetype_find_table(const struct truetype_face *face, uint32_t tag,
			const uint8_t **table, uint32_t *size);

/*
 * The variations of a face at its instance (variation.c): how far the
 * points of a glyph, its components and phantom points move, and a
 * glyph's advance in design units.
 */
int truetype_vary_points(const struct truetype_face *face, unsigned glyph,
			 const struct truetype_outline_point *points,
			 unsigned point_count, const unsigned *ends,
			 unsigned contour_count, unsigned end_base,
			 unsigned long *work, float *delta_x, float *delta_y);
int truetype_vary_advance(const struct truetype_face *face, unsigned glyph,
			  int *units);

/*
 * How many points gvar numbers for a glyph before its phantom points
 * (contour.c): a simple glyph's points, or a composite's components.
 */
int truetype_contour_item_count(const struct truetype_face *face,
				unsigned glyph, unsigned *count);

/*
 * Finds the face that draws a glyph number among a face's companions
 * (companion.c), and the glyph's number in it.
 */
struct truetype_face *truetype_resolve(struct truetype_face *face,
				       unsigned *glyph);
const struct truetype_face *truetype_resolve_const(
	const struct truetype_face *face, unsigned *glyph);

int truetype_glyph_range(const struct truetype_face *face, unsigned glyph,
			uint32_t *offset, uint32_t *length);

/*
 * The CFF outlines (cff.c): opens the table of a face whose em is
 * units_per_em, and reads one glyph's contours, in design units, under
 * the contract of truetype_contour_points().
 */
int truetype_cff_open(const uint8_t *data, uint32_t size,
		      unsigned units_per_em, struct truetype_cff **result);
void truetype_cff_close(struct truetype_cff *cff);
int truetype_cff_points(const struct truetype_cff *cff, unsigned glyph,
			struct truetype_glyph_outline *outline);

int truetype_outline_load(struct truetype_face *face, unsigned glyph,
			  struct truetype_outline *outline, unsigned depth);
int truetype_contour_points(const struct truetype_face *face, unsigned glyph,
			    unsigned depth,
			    struct truetype_glyph_outline *outline);
int truetype_advance(const struct truetype_face *face, unsigned glyph,
		     int *advance);
void truetype_outline_bounds(const struct truetype_outline *outline,
			     float *minimum_x, float *minimum_y,
			     float *maximum_x, float *maximum_y);

/*
 * Thickens an outline (outline.c) by the given strengths across and up and
 * down, in pixels and not negative; both zero leaves it as it is.  Only the
 * x and y of the points change: the points, the contours and the on-curve
 * marks stay.  Returns 0, or ENOMEM with the outline untouched.
 */
int truetype_outline_embolden(struct truetype_outline *outline,
			      float x_strength, float y_strength);

/* Moves every point of an outline right by slant times its height over the baseline. */
void truetype_outline_slant(struct truetype_outline *outline, float slant);

void truetype_rasterize(const struct truetype_outline *outline,
			const struct truetype_glyph *metrics,
			uint8_t *bitmap, size_t stride);

/*
 * Turns a measurement in font units into whole pixels.
 *
 * up rounds toward positive infinity and down toward negative, so that a
 * glyph's box never loses the fraction of a pixel it reaches into.
 */
int truetype_scale_up(const struct truetype_face *face, int value);
int truetype_scale_down(const struct truetype_face *face, int value);
float truetype_scale(const struct truetype_face *face);

#endif
