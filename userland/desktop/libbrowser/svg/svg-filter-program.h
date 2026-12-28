/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A <filter> made ready to run (Filter Effects 1): its primitives as steps
 * over pictures, with nothing left to ask the document.  The program is one
 * block with no pointer in it, so that a copy of it is a copy of its bytes
 * and two are compared by them: the header, the steps after it and the
 * values of the transfer functions' tables after those.  Lengths are in
 * pixels, measured from an origin the program's maker chose.
 */

#ifndef KEILAND_BROWSER_SVG_FILTER_PROGRAM_H
#define KEILAND_BROWSER_SVG_FILTER_PROGRAM_H

#include "svg/svg-filter.h"

#include <stddef.h>
#include <stdint.h>

/*
 * The most steps a program has (a filter that asks for more is not applied),
 * and the farthest its result spreads past a picture, in pixels.
 */
#define SVG_FILTER_STEPS_MAX	256
#define SVG_FILTER_GROW_MAX	16384.0f

/* What a step does. */
enum svg_filter_step_kind {
	/* A transparent picture, which a feMerge starts from. */
	SVG_FILTER_STEP_CLEAR,
	/* A color over the whole picture. */
	SVG_FILTER_STEP_FLOOD,
	/* in2 over in, in's picture taken over: in is the step before, which no other step reads. */
	SVG_FILTER_STEP_OVER,
	/* in and in2 put together by an operator, or blended by a mode. */
	SVG_FILTER_STEP_COMPOSITE,
	SVG_FILTER_STEP_BLEND,
	/* in blurred, moved, or with a drop shadow under it. */
	SVG_FILTER_STEP_BLUR,
	SVG_FILTER_STEP_OFFSET,
	SVG_FILTER_STEP_SHADOW,
	/* in's colors by a matrix, a CSS color function or the four channels' transfer functions. */
	SVG_FILTER_STEP_MATRIX,
	SVG_FILTER_STEP_FUNCTION,
	SVG_FILTER_STEP_TRANSFER,
	/* A primitive not known passes in on. */
	SVG_FILTER_STEP_COPY
};

/* The inputs that are not a step's result (a step's result is named by its index). */
#define SVG_FILTER_SOURCE_GRAPHIC	(-1)
#define SVG_FILTER_SOURCE_ALPHA		(-2)

/* One channel's transfer function: its kind and numbers, a table's values count values from first of the program's. */
struct svg_filter_step_transfer {
	int kind;
	int first;
	int count;
	float slope;
	float intercept;
	float amplitude;
	float exponent;
	float offset;
};

/* One step: what it does, what it reads and the numbers it takes. */
struct svg_filter_step {
	/* An svg_filter_step_kind. */
	int kind;
	/* Nonzero when it works in, and leaves, linearRGB (a flood leaves sRGB). */
	int linear;
	/* What it reads: SVG_FILTER_SOURCE_GRAPHIC, SVG_FILTER_SOURCE_ALPHA or an earlier step. */
	int in;
	int in2;
	/* Nonzero when its result is cut to box (left, top, right, bottom). */
	int cropped;
	int box[4];
	/* A blur's and a shadow's deviations, and a move's and a shadow's offset (x, y). */
	float sigma[2];
	float shift[2];
	/* A flood's and a shadow's color, not premultiplied, in the space the step leaves. */
	float color[4];
	/* A composite's operator, a blend's mode or a CSS color function's kind, and that function's amount. */
	int operation;
	float amount;
	/* An arithmetic composite's k1 to k4. */
	float k[4];
	/* A matrix's rows. */
	float matrix[4][5];
	/* The transfer functions of r, g, b and a. */
	struct svg_filter_step_transfer transfer[4];
};

/* The header of a program. */
struct svg_filter_program {
	/* The bytes of the whole block, and a hash of them taken with this field 0 (svg_filter_program_seal). */
	size_t bytes;
	uint64_t hash;
	/* The steps (the last one's result is the filter's; none makes a transparent picture) and the table values. */
	int step_count;
	int value_count;
	/* Nonzero when the filter asks for more results than one may name, or for too many steps: it is not applied. */
	int refused;
	/* The filter region (x, y, width, height) from the origin. */
	float region[4];
	/* How far from a pixel its input is read (left, top, right, bottom). */
	float reach[4];
	/* How far the filter's result may spread past the picture's rectangle it is applied to (left, top, right, bottom). */
	float grow[4];
	/* The factors the lengths have been scaled by (x, y). */
	float scale[2];
};

/* Makes a program of its steps and table values, the header's other fields copied from header; NULL when memory runs out. */
struct svg_filter_program *svg_filter_program_make(const struct svg_filter_program *header, const struct svg_filter_step *steps, const float *values);

/* Takes a program's hash again, after its bytes were changed in place (a maker's function does it itself). */
void svg_filter_program_seal(struct svg_filter_program *program);

/* The steps of a program. */
const struct svg_filter_step *svg_filter_program_steps(const struct svg_filter_program *program);

/*
 * Runs a program on a picture (the SourceGraphic, sRGB), whose pixel (0, 0)
 * is at (-origin_x, -origin_y) from the program's origin; the picture becomes
 * the result, in sRGB, its pixels possibly another block.  Returns 0 or
 * ENOMEM, the picture's pixels then changed or none (fit only to be given
 * back).
 */
int svg_filter_program_run(const struct svg_filter_program *program, struct svg_filter_image *picture, int origin_x, int origin_y);

/*
 * The last step that reads each step's result (-1 for none; last_read holds
 * step_count values), and each source (-1 for none), so that a picture is
 * given back once nothing reads it again.
 */
void svg_filter_program_last_reads(const struct svg_filter_program *program, int *last_read, int *source_read, int *alpha_read);

/* What the CPU pays to run a program, in units a pixel (a unit about ten nanoseconds a pixel). */
uint32_t svg_filter_program_weight(const struct svg_filter_program *program);

/* The whole pixels the filter region spans from the origin (left, top, right, bottom); none for an empty region. */
void svg_filter_program_region_box(const struct svg_filter_program *program, int box[4]);

/*
 * Cuts every step's result to the filter region, as an element's filter does: a step with a box of its own keeps the
 * part of it inside the region.  For a program made for a picture larger than the region.
 */
void svg_filter_program_cut_region(struct svg_filter_program *program);

/* A copy of a program with every length scaled by sx and sy; the caller gives it back with free(); NULL when memory runs out. */
struct svg_filter_program *svg_filter_program_scaled(const struct svg_filter_program *program, float sx, float sy);

#endif
