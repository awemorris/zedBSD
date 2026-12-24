/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The conversion of a decoded image into the output layouts.
 */

#include "output.h"

/*
 * The YUV to RGB conversion in fixed point.
 *
 * Values referenced: ITU-R BT.601 (Kr 0.299, Kb 0.114; Y' from 16 to 235,
 * Cb and Cr from 16 to 240 around 128).
 *
 * With Kg = 1 - Kr - Kb, the full-range components are
 *
 *   R = 255/219 (Y' - 16) + 255/224 * 2 (1 - Kr) (Cr - 128)
 *   G = 255/219 (Y' - 16) - 255/224 * 2 (1 - Kb) Kb / Kg (Cb - 128)
 *                         - 255/224 * 2 (1 - Kr) Kr / Kg (Cr - 128)
 *   B = 255/219 (Y' - 16) + 255/224 * 2 (1 - Kb) (Cb - 128)
 *
 * Each multiplier is taken 2^14 times and rounded to the nearest:
 *
 *   Y'          1.164384 * 16384 = 19077.3 -> 19077
 *   Cr in red   1.596027 * 16384 = 26149.3 -> 26149
 *   Cb in green 0.391762 * 16384 =  6418.6 ->  6419
 *   Cr in green 0.812968 * 16384 = 13319.7 -> 13320
 *   Cb in blue  2.017232 * 16384 = 33050.3 -> 33050
 *
 * A product of an 8-bit sample and a multiplier drops its low 8 bits before
 * the sum, which leaves a sum in 64ths.  The offset of a component is what
 * the biases 16 and 128 contribute, in 64ths, plus one half (32), of which
 * the integer part is kept:
 *
 *   red   -222.92157 * 64 + 32 = -14234.98 -> -14234
 *   green  135.57530 * 64 + 32 =   8708.82 ->   8708
 *   blue  -276.83585 * 64 + 32 = -17685.49 -> -17685
 *
 * Dropping the 6 bits of the sum then rounds, and the result is held to
 * 0..255.
 */
#define OUTPUT_LUMA_SCALE	19077U
#define OUTPUT_CR_IN_RED	26149U
#define OUTPUT_CB_IN_GREEN	6419U
#define OUTPUT_CR_IN_GREEN	13320U
#define OUTPUT_CB_IN_BLUE	33050U
#define OUTPUT_RED_BIAS		(-14234)
#define OUTPUT_GREEN_BIAS	8708
#define OUTPUT_BLUE_BIAS	(-17685)

/* The fraction bits of a sum, and those a product drops. */
#define OUTPUT_SUM_FRACTION	6
#define OUTPUT_PRODUCT_DROP	8

/* The components of an RGB triple. */
#define OUTPUT_COMPONENTS	3U

/*
 * How one output component is made: the sizes of the multipliers of Cb and
 * Cr in 2^14ths, the sign both of their shares take, and the offset in
 * 64ths.  Luma counts alike in every component.
 */
struct output_recipe {
	unsigned blue_difference;
	unsigned red_difference;
	int chroma_sign;
	int bias;
};

/*
 * The recipes of red, green and blue, in the order of the triple.  Constant
 * for the life of the program.
 */
static const struct output_recipe output_recipes[OUTPUT_COMPONENTS] = {
	{ 0U, OUTPUT_CR_IN_RED, 1, OUTPUT_RED_BIAS },
	{ OUTPUT_CB_IN_GREEN, OUTPUT_CR_IN_GREEN, -1, OUTPUT_GREEN_BIAS },
	{ OUTPUT_CB_IN_BLUE, 0U, 1, OUTPUT_BLUE_BIAS }
};

static int output_multiply(unsigned sample, unsigned factor);
static unsigned output_clip(int sum);
static unsigned output_chroma(const uint8_t *plane, ptrdiff_t stride, unsigned plane_width, unsigned plane_height, unsigned x, unsigned y, int fancy);
static void output_store(const struct webpc_layout *layout, uint8_t *pixel, unsigned red, unsigned green, unsigned blue, unsigned alpha);

/*
 * Converts one pixel's Y', Cb and Cr to red, green and blue, as output.h
 * describes.
 */
void
webpc_output_yuv_pixel(
	unsigned y,
	unsigned u,
	unsigned v,
	uint8_t rgb[3])
{
	const struct output_recipe *recipe;
	unsigned component;
	unsigned level;
	int luma;
	int chroma;
	int sum;

	/* Takes luma's share, which every component starts from. */
	luma = output_multiply(y, OUTPUT_LUMA_SCALE);

	/* Makes each component by its recipe. */
	for (component = 0; component < OUTPUT_COMPONENTS; component++) {
		recipe = &output_recipes[component];

		/* Gathers the shares of the two chroma samples. */
		chroma = output_multiply(u, recipe->blue_difference);
		chroma += output_multiply(v, recipe->red_difference);

		/* Adds them to luma and the offset with the component's sign. */
		sum = luma + recipe->chroma_sign * chroma + recipe->bias;

		/* Brings the sum to an 8-bit component. */
		level = output_clip(sum);
		rgb[component] = (uint8_t)level;
	}
}

/*
 * Premultiplies a component x (0..255) by alpha a (0..255): x * a / 255,
 * rounded down (x itself when a is 255).
 */
unsigned
webpc_output_premultiply(
	unsigned x,
	unsigned a)
{
	unsigned product;

	/* An opaque pixel keeps its colour exactly. */
	if (a == 255U)
		return x;

	/* The product is at most 255 * 255, so the division is the floor of x * a / 255. */
	product = x * a;

	/* Reports the premultiplied component. */
	return product / 255U;
}

/*
 * Writes a lossy image as RGB rows: the row of image row r starts at
 * first_row + r * row_step (row_step negative to flip; the caller has
 * checked that every row fits its buffer).
 */
void
webpc_output_from_yuv(
	const struct webpc_yuv_view *image,
	const uint8_t *alpha,
	ptrdiff_t alpha_stride,
	int fancy,
	const struct webpc_layout *layout,
	uint8_t *first_row,
	ptrdiff_t row_step)
{
	unsigned plane_width;
	unsigned plane_height;
	unsigned x;
	unsigned y;
	unsigned u;
	unsigned v;
	unsigned alpha_value;
	uint8_t rgb[3];
	const uint8_t *luma_row;
	const uint8_t *alpha_row;
	uint8_t *out_row;

	/* The chroma planes are half the size, rounded up. */
	plane_width = (image->width + 1U) / 2U;
	plane_height = (image->height + 1U) / 2U;

	/* Converts every image row. */
	for (y = 0; y < image->height; y++) {
		/* The row's sources and its destination. */
		luma_row = image->y + (ptrdiff_t)y * image->y_stride;
		alpha_row = NULL;
		if (alpha != NULL)
			alpha_row = alpha + (ptrdiff_t)y * alpha_stride;
		out_row = first_row + (ptrdiff_t)y * row_step;

		/* Converts every pixel of the row. */
		for (x = 0; x < image->width; x++) {
			/* The pixel's chroma, interpolated or copied. */
			u = output_chroma(image->u, image->uv_stride, plane_width, plane_height, x, y, fancy);
			v = output_chroma(image->v, image->uv_stride, plane_width, plane_height, x, y, fancy);

			/* The colour from the YUV triple. */
			webpc_output_yuv_pixel(luma_row[x], u, v, rgb);

			/* Without an alpha plane the pixel is opaque. */
			alpha_value = 255U;
			if (alpha_row != NULL)
				alpha_value = alpha_row[x];

			/* Stores the pixel in the layout. */
			output_store(layout, out_row + (size_t)x * layout->bytes, rgb[0], rgb[1], rgb[2], alpha_value);
		}
	}
}

/*
 * Writes a lossless image (width * height ARGB pixels, rows top to bottom)
 * as rows of layout, the row of image row r at first_row + r * row_step.
 */
void
webpc_output_from_argb(
	const uint32_t *pixels,
	unsigned width,
	unsigned height,
	const struct webpc_layout *layout,
	uint8_t *first_row,
	ptrdiff_t row_step)
{
	unsigned x;
	unsigned y;
	uint32_t argb;
	const uint32_t *in_row;
	uint8_t *out_row;

	/* Converts every image row. */
	for (y = 0; y < height; y++) {
		/* The row's source and its destination. */
		in_row = pixels + (size_t)y * width;
		out_row = first_row + (ptrdiff_t)y * row_step;

		/* Converts every pixel of the row. */
		for (x = 0; x < width; x++) {
			/* The pixel's four 8-bit components are in alpha, red, green, blue order. */
			argb = in_row[x];

			/* Stores the pixel in the layout. */
			output_store(
				layout,
				out_row + (size_t)x * layout->bytes,
				(argb >> 16) & 0xffU,
				(argb >> 8) & 0xffU,
				argb & 0xffU,
				argb >> 24);
		}
	}
}

/*
 * Gives the share of one sample in a component's sum: the product with the
 * multiplier's size, less its low 8 bits.
 */
static int
output_multiply(
	unsigned sample,
	unsigned factor)
{
	unsigned product;

	/* At most 255 * 33050, well inside an int after the shift. */
	product = sample * factor;
	return (int)(product >> OUTPUT_PRODUCT_DROP);
}

/* Drops the fraction of a sum and holds the result to 0..255. */
static unsigned
output_clip(
	int sum)
{
	unsigned level;

	/* Below black (a negative sum is never shifted). */
	if (sum < 0)
		return 0U;

	/* Above white. */
	level = (unsigned)sum >> OUTPUT_SUM_FRACTION;
	if (level > 255U)
		return 255U;

	/* The component itself. */
	return level;
}

/*
 * Gives the chroma of pixel (x, y) from one chroma plane: the 9-3-3-1
 * interpolation of the four nearest samples with fancy, else the sample of
 * the 2x2 block the pixel is in.
 */
static unsigned
output_chroma(
	const uint8_t *plane,
	ptrdiff_t stride,
	unsigned plane_width,
	unsigned plane_height,
	unsigned x,
	unsigned y,
	int fancy)
{
	unsigned column;
	unsigned row;
	unsigned side_column;
	unsigned side_row;
	unsigned near_sample;
	unsigned horizontal;
	unsigned vertical;
	unsigned diagonal;
	const uint8_t *near_row;
	const uint8_t *side_row_pointer;

	/* The sample of the 2x2 block the pixel is in. */
	column = x / 2U;
	row = y / 2U;
	near_row = plane + (ptrdiff_t)row * stride;

	/* Without fancy upsampling the block's sample is copied. */
	if (!fancy)
		return near_row[column];

	/* The neighbouring sample is on the left for an even coordinate and on the right for an odd one. */
	side_column = column + 1U;
	if ((x & 1U) == 0U)
		side_column = column - 1U;
	side_row = row + 1U;
	if ((y & 1U) == 0U)
		side_row = row - 1U;

	/* A neighbour beyond the plane takes the edge sample (0 - 1 wraps to a value above the size). */
	if (side_column >= plane_width) {
		if (column == 0U)
			side_column = 0U;
		else
			side_column = plane_width - 1U;
	}

	/* The same for the row. */
	if (side_row >= plane_height) {
		if (row == 0U)
			side_row = 0U;
		else
			side_row = plane_height - 1U;
	}

	/* The four samples: the nearest, the horizontal and vertical neighbours, and the diagonal one. */
	side_row_pointer = plane + (ptrdiff_t)side_row * stride;
	near_sample = near_row[column];
	horizontal = near_row[side_column];
	vertical = side_row_pointer[column];
	diagonal = side_row_pointer[side_column];

	/* Succeeded: the 9-3-3-1 weighted mean, rounded. */
	return (9U * near_sample + 3U * horizontal + 3U * vertical + diagonal + 8U) >> 4;
}

/*
 * Writes one pixel's bytes in a layout: the colour at the layout's offsets
 * (multiplied by alpha with premultiply) and alpha where the layout has it.
 */
static void
output_store(
	const struct webpc_layout *layout,
	uint8_t *pixel,
	unsigned red,
	unsigned green,
	unsigned blue,
	unsigned alpha)
{
	/* A premultiplied layout multiplies the colour by the alpha. */
	if (layout->premultiply) {
		red = webpc_output_premultiply(red, alpha);
		green = webpc_output_premultiply(green, alpha);
		blue = webpc_output_premultiply(blue, alpha);
	}

	/* The colour goes to the layout's offsets. */
	pixel[layout->red] = (uint8_t)red;
	pixel[layout->green] = (uint8_t)green;
	pixel[layout->blue] = (uint8_t)blue;

	/* A layout without alpha leaves it out. */
	if (layout->alpha >= 0)
		pixel[layout->alpha] = (uint8_t)alpha;
}
