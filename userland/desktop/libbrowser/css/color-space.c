/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The conversion of a color between sRGB and the other color spaces of CSS Color 4
 * (https://drafts.csswg.org/css-color-4/#color-conversion-code): the rgb spaces (srgb-linear, display-p3,
 * display-p3-linear, a98-rgb, prophoto-rgb, rec2020), XYZ (D65 and D50), CIE Lab and LCH, OKLab and OKLCH, HSL and HWB.
 * A color is three components in the order of its space (for a polar one, its hue in degrees is the first for hsl and
 * hwb, the last for lch and oklch).  A hue that means nothing for the color (a gray) is NaN, the "missing" hue.
 */

#include "css/internal.h"

#include <math.h>
#include <string.h>

/* An rgb color space: its transfer function, whether its white is D50, and its matrices to and from XYZ. */
#define COLOR_TRANSFER_LINEAR 0
#define COLOR_TRANSFER_SRGB 1
#define COLOR_TRANSFER_A98 2
#define COLOR_TRANSFER_PROPHOTO 3
#define COLOR_TRANSFER_REC2020 4
struct color_space_rgb {
	int transfer;
	int d50;
	double to_xyz[9];
	double from_xyz[9];
};

/* The matrices of CSS Color 4, in the order of enum css_color_space. */
static const struct color_space_rgb color_space_rgb[] = {
	{ COLOR_TRANSFER_SRGB, 0,
	    { 506752.0 / 1228815, 87881.0 / 245763, 12673.0 / 70218, 87098.0 / 409605, 175762.0 / 245763, 12673.0 / 175545,
	    7918.0 / 409605, 87881.0 / 737289, 1001167.0 / 1053270 },
	    { 12831.0 / 3959, -329.0 / 214, -1974.0 / 3959, -851781.0 / 878810, 1648619.0 / 878810, 36519.0 / 878810,
	    705.0 / 12673, -2585.0 / 12673, 705.0 / 667 } },
	{ COLOR_TRANSFER_LINEAR, 0,
	    { 506752.0 / 1228815, 87881.0 / 245763, 12673.0 / 70218, 87098.0 / 409605, 175762.0 / 245763, 12673.0 / 175545,
	    7918.0 / 409605, 87881.0 / 737289, 1001167.0 / 1053270 },
	    { 12831.0 / 3959, -329.0 / 214, -1974.0 / 3959, -851781.0 / 878810, 1648619.0 / 878810, 36519.0 / 878810,
	    705.0 / 12673, -2585.0 / 12673, 705.0 / 667 } },
	{ COLOR_TRANSFER_SRGB, 0,
	    { 608311.0 / 1250200, 189793.0 / 714400, 198249.0 / 1000160, 35783.0 / 156275, 247089.0 / 357200, 198249.0 / 2500400,
	    0.0, 32229.0 / 714400, 5220557.0 / 5000800 },
	    { 446124.0 / 178915, -333277.0 / 357830, -72051.0 / 178915, -14852.0 / 17905, 63121.0 / 35810, 423.0 / 17905,
	    11844.0 / 330415, -50337.0 / 660830, 316169.0 / 330415 } },
	{ COLOR_TRANSFER_LINEAR, 0,
	    { 608311.0 / 1250200, 189793.0 / 714400, 198249.0 / 1000160, 35783.0 / 156275, 247089.0 / 357200, 198249.0 / 2500400,
	    0.0, 32229.0 / 714400, 5220557.0 / 5000800 },
	    { 446124.0 / 178915, -333277.0 / 357830, -72051.0 / 178915, -14852.0 / 17905, 63121.0 / 35810, 423.0 / 17905,
	    11844.0 / 330415, -50337.0 / 660830, 316169.0 / 330415 } },
	{ COLOR_TRANSFER_A98, 0,
	    { 573536.0 / 994567, 263643.0 / 1420810, 187206.0 / 994567, 591459.0 / 1989134, 6239551.0 / 9945670, 374412.0 / 4972835,
	    53769.0 / 1989134, 351524.0 / 4972835, 4929758.0 / 4972835 },
	    { 1829569.0 / 896150, -506331.0 / 896150, -308931.0 / 896150, -851781.0 / 878810, 1648619.0 / 878810, 36519.0 / 878810,
	    16779.0 / 1248040, -147721.0 / 1248040, 1266979.0 / 1248040 } },
	{ COLOR_TRANSFER_PROPHOTO, 1,
	    { 0.7977666449006423, 0.13518129740053308, 0.0313477341283922, 0.2880748288194013, 0.711835234241873,
	    0.00008993693872564, 0.0, 0.0, 0.8251046025104602 },
	    { 1.3457868816471583, -0.25557208737979464, -0.05110186497554526, -0.5446307051249019, 1.5082477428451468,
	    0.02052744743642139, 0.0, 0.0, 1.2119675456389452 } },
	{ COLOR_TRANSFER_REC2020, 0,
	    { 63426534.0 / 99577255, 20160776.0 / 139408157, 47086771.0 / 278816314, 26158966.0 / 99577255,
	    472592308.0 / 697040785, 8267143.0 / 139408157, 0.0, 19567812.0 / 697040785, 295819943.0 / 278816314 },
	    { 30757411.0 / 17917100, -6372589.0 / 17917100, -4539589.0 / 17917100, -19765991.0 / 29648200,
	    47925759.0 / 29648200, 467509.0 / 29648200, 792561.0 / 44930125, -1921689.0 / 44930125, 42328811.0 / 44930125 } }
};

/* Bradford's chromatic adaptation between D65 and D50, the D50 white, and OKLab's matrices from and to XYZ (D65). */
static const double color_space_d65_to_d50[9] = {
	1.0479297925449969, 0.022946870601609652, -0.05019226628920524, 0.02962780877005599, 0.9904344267538799,
	-0.017073799063418826, -0.009243040646204504, 0.015055191490298152, 0.7518742814281371
};
static const double color_space_d50_to_d65[9] = {
	0.955473421488075, -0.02309845494876471, 0.06325924320057072, -0.0283697093338637, 1.0099953980813041,
	0.021041441191917323, 0.012314014864481998, -0.020507649298898964, 1.330365926242124
};
static const double color_space_d50_white[3] = { 0.3457 / 0.3585, 1.0, (1.0 - 0.3457 - 0.3585) / 0.3585 };
static const double color_space_xyz_to_lms[9] = {
	0.8190224379967030, 0.3619062600528904, -0.1288737815209879, 0.0329836539323885, 0.9292868615863434,
	0.0361446663506424, 0.0481771893596242, 0.2642395317527308, 0.6335478284694309
};
static const double color_space_lms_to_oklab[9] = {
	0.2104542683093140, 0.7936177747023054, -0.0040720430116193, 1.9779985324311684, -2.4285922420485799,
	0.4505937096174110, 0.0259040424655478, 0.7827717124575296, -0.8086757549230774
};
static const double color_space_oklab_to_lms[9] = {
	1.0, 0.3963377773761749, 0.2158037573099136, 1.0, -0.1055613458156586, -0.0638541728258133,
	1.0, -0.0894841775298119, -1.2914855480194092
};
static const double color_space_lms_to_xyz[9] = {
	1.2268798758459243, -0.5578149944602171, 0.2813910456659647, -0.0405757452148008, 1.1122868032803170,
	-0.0717110580655164, -0.0763729366746601, -0.4214933324022432, 1.5869240198367816
};

/* Multiplies a vector of three by a matrix, in place. */
static void
color_space_matrix(
	const double *matrix,
	double *v)
{
	double x;
	double y;
	double z;

	x = v[0];
	y = v[1];
	z = v[2];
	v[0] = matrix[0] * x + matrix[1] * y + matrix[2] * z;
	v[1] = matrix[3] * x + matrix[4] * y + matrix[5] * z;
	v[2] = matrix[6] * x + matrix[7] * y + matrix[8] * z;
}

/* Applies a transfer function (decode: from encoded to linear), keeping the sign. */
static double
color_space_transfer(
	int transfer,
	double value,
	int decode)
{
	const double alpha = 1.09929682680944;
	const double beta = 0.018053968510807;
	double sign;
	double a;

	sign = value < 0.0 ? -1.0 : 1.0;
	a = fabs(value);
	switch (transfer) {
	case COLOR_TRANSFER_SRGB:
		if (decode)
			a = a <= 0.04045 ? a / 12.92 : pow((a + 0.055) / 1.055, 2.4);
		else
			a = a > 0.0031308 ? 1.055 * pow(a, 1.0 / 2.4) - 0.055 : a * 12.92;
		break;
	case COLOR_TRANSFER_A98:
		a = pow(a, decode ? 563.0 / 256.0 : 256.0 / 563.0);
		break;
	case COLOR_TRANSFER_PROPHOTO:
		if (decode)
			a = a <= 16.0 / 512.0 ? a / 16.0 : pow(a, 1.8);
		else
			a = a >= 1.0 / 512.0 ? pow(a, 1.0 / 1.8) : a * 16.0;
		break;
	case COLOR_TRANSFER_REC2020:
		if (decode)
			a = a < beta * 4.5 ? a / 4.5 : pow((a + alpha - 1.0) / alpha, 1.0 / 0.45);
		else
			a = a > beta ? alpha * pow(a, 0.45) - (alpha - 1.0) : a * 4.5;
		break;
	default:
		break;
	}
	return sign * a;
}

/* Converts a color between sRGB (encoded, 0 to 1) and a space; a hue that is powerless becomes NaN (missing). */
static void
color_space_convert(
	int space,
	double *c,
	int from_srgb)
{
	double polar[3];
	double f[3];
	double high;
	double low;
	double lightness;
	double kappa;
	double epsilon;
	int index;

	kappa = 24389.0 / 27.0;
	epsilon = 216.0 / 24389.0;

	/* sRGB is itself, and linear sRGB only its transfer function away (neither through XYZ, which rounds). */
	if (space == CSS_COLOR_SPACE_SRGB)
		return;
	if (space == CSS_COLOR_SPACE_SRGB_LINEAR) {
		for (index = 0; index < 3; index++)
			c[index] = color_space_transfer(COLOR_TRANSFER_SRGB, c[index], from_srgb);
		return;
	}
	if (space == CSS_COLOR_SPACE_HSL || space == CSS_COLOR_SPACE_HWB) {
		if (from_srgb) {
			/* The hue of the largest channel, the lightness of the middle, the saturation of the spread. */
			high = fmax(c[0], fmax(c[1], c[2]));
			low = fmin(c[0], fmin(c[1], c[2]));
			lightness = (high + low) / 2.0;
			polar[0] = NAN;
			if (high - low > 0.0) {
				if (high == c[0])
					polar[0] = (c[1] - c[2]) / (high - low) + (c[1] < c[2] ? 6.0 : 0.0);
				else if (high == c[1])
					polar[0] = (c[2] - c[0]) / (high - low) + 2.0;
				else
					polar[0] = (c[0] - c[1]) / (high - low) + 4.0;
				polar[0] *= 60.0;
			}
			if (space == CSS_COLOR_SPACE_HWB) {
				c[1] = low;
				c[2] = 1.0 - high;
			} else {
				c[1] = (lightness == 0.0 || lightness == 1.0) ? 0.0 : (high - lightness) / fmin(lightness, 1.0 - lightness);
				c[2] = lightness;
			}
			c[0] = polar[0];
			return;
		}

		/* Back: hwb is the pure hue of hsl between its whiteness and its blackness. */
		polar[1] = 0.0;
		polar[2] = 0.0;
		if (space == CSS_COLOR_SPACE_HWB) {
			if (c[1] + c[2] >= 1.0) {
				c[0] = c[1] / (c[1] + c[2]);
				c[1] = c[0];
				c[2] = c[0];
				return;
			}
			polar[1] = c[1];
			polar[2] = c[2];
			c[1] = 1.0;
			c[2] = 0.5;
		}
		polar[0] = fmod(c[0], 360.0);
		if (polar[0] < 0.0)
			polar[0] += 360.0;
		lightness = c[1] * fmin(c[2], 1.0 - c[2]);
		for (index = 0; index < 3; index++) {
			high = fmod((index == 0 ? 0.0 : index == 1 ? 8.0 : 4.0) + polar[0] / 30.0, 12.0);
			f[index] = c[2] - lightness * fmax(-1.0, fmin(fmin(high - 3.0, 9.0 - high), 1.0));
		}
		for (index = 0; index < 3; index++)
			c[index] = space == CSS_COLOR_SPACE_HWB ? f[index] * (1.0 - polar[2]) + (1.0 - f[index]) * polar[1] : f[index];
		return;
	}

	if (from_srgb) {
		/* sRGB to XYZ (D65). */
		for (index = 0; index < 3; index++)
			c[index] = color_space_transfer(COLOR_TRANSFER_SRGB, c[index], 1);
		color_space_matrix(color_space_rgb[CSS_COLOR_SPACE_SRGB].to_xyz, c);

		/* XYZ to the space. */
		if (space <= CSS_COLOR_SPACE_REC2020) {
			if (color_space_rgb[space].d50)
				color_space_matrix(color_space_d65_to_d50, c);
			color_space_matrix(color_space_rgb[space].from_xyz, c);
			for (index = 0; index < 3; index++)
				c[index] = color_space_transfer(color_space_rgb[space].transfer, c[index], 0);
		} else if (space == CSS_COLOR_SPACE_XYZ_D50) {
			color_space_matrix(color_space_d65_to_d50, c);
		} else if (space == CSS_COLOR_SPACE_LAB || space == CSS_COLOR_SPACE_LCH) {
			color_space_matrix(color_space_d65_to_d50, c);
			for (index = 0; index < 3; index++) {
				c[index] /= color_space_d50_white[index];
				f[index] = c[index] > epsilon ? cbrt(c[index]) : (kappa * c[index] + 16.0) / 116.0;
			}
			c[0] = 116.0 * f[1] - 16.0;
			c[1] = 500.0 * (f[0] - f[1]);
			c[2] = 200.0 * (f[1] - f[2]);
		} else if (space == CSS_COLOR_SPACE_OKLAB || space == CSS_COLOR_SPACE_OKLCH) {
			color_space_matrix(color_space_xyz_to_lms, c);
			for (index = 0; index < 3; index++)
				c[index] = cbrt(c[index]);
			color_space_matrix(color_space_lms_to_oklab, c);
		}

		/* The polar forms: chroma and hue, the hue missing when the chroma is all but zero. */
		if (space == CSS_COLOR_SPACE_LCH || space == CSS_COLOR_SPACE_OKLCH) {
			polar[1] = sqrt(c[1] * c[1] + c[2] * c[2]);
			polar[2] = atan2(c[2], c[1]) * 180.0 / 3.14159265358979323846;
			if (polar[2] < 0.0)
				polar[2] += 360.0;
			if (polar[1] <= (space == CSS_COLOR_SPACE_LCH ? 0.0015 : 0.000004))
				polar[2] = NAN;
			c[1] = polar[1];
			c[2] = polar[2];
		}
		return;
	}

	/* Back from the polar forms. */
	if (space == CSS_COLOR_SPACE_LCH || space == CSS_COLOR_SPACE_OKLCH) {
		polar[2] = c[2] * 3.14159265358979323846 / 180.0;
		polar[1] = c[1];
		c[1] = polar[1] * cos(polar[2]);
		c[2] = polar[1] * sin(polar[2]);
	}

	/* The space to XYZ (D65). */
	if (space <= CSS_COLOR_SPACE_REC2020) {
		for (index = 0; index < 3; index++)
			c[index] = color_space_transfer(color_space_rgb[space].transfer, c[index], 1);
		color_space_matrix(color_space_rgb[space].to_xyz, c);
		if (color_space_rgb[space].d50)
			color_space_matrix(color_space_d50_to_d65, c);
	} else if (space == CSS_COLOR_SPACE_XYZ_D50) {
		color_space_matrix(color_space_d50_to_d65, c);
	} else if (space == CSS_COLOR_SPACE_LAB || space == CSS_COLOR_SPACE_LCH) {
		f[1] = (c[0] + 16.0) / 116.0;
		f[0] = c[1] / 500.0 + f[1];
		f[2] = f[1] - c[2] / 200.0;
		polar[0] = f[0] * f[0] * f[0] > epsilon ? f[0] * f[0] * f[0] : (116.0 * f[0] - 16.0) / kappa;
		polar[1] = c[0] > kappa * epsilon ? f[1] * f[1] * f[1] : c[0] / kappa;
		polar[2] = f[2] * f[2] * f[2] > epsilon ? f[2] * f[2] * f[2] : (116.0 * f[2] - 16.0) / kappa;
		for (index = 0; index < 3; index++)
			c[index] = polar[index] * color_space_d50_white[index];
		color_space_matrix(color_space_d50_to_d65, c);
	} else if (space == CSS_COLOR_SPACE_OKLAB || space == CSS_COLOR_SPACE_OKLCH) {
		color_space_matrix(color_space_oklab_to_lms, c);
		for (index = 0; index < 3; index++)
			c[index] = c[index] * c[index] * c[index];
		color_space_matrix(color_space_lms_to_xyz, c);
	}

	/* XYZ (D65) to sRGB. */
	color_space_matrix(color_space_rgb[CSS_COLOR_SPACE_SRGB].from_xyz, c);
	for (index = 0; index < 3; index++)
		c[index] = color_space_transfer(COLOR_TRANSFER_SRGB, c[index], 0);
}

/* Converts a color of sRGB (encoded, each from 0 to 1) to the components of a space. */
void
css_color_from_srgb(
	int space,
	double c[3])
{
	color_space_convert(space, c, 1);
}

/* Converts the components of a space to sRGB (encoded, not clipped to its gamut). */
void
css_color_to_srgb(
	int space,
	double c[3])
{
	color_space_convert(space, c, 0);
}

/* Returns which component of a space is its hue (0 for hsl and hwb, 2 for lch and oklch), or -1 when it has none. */
int
css_color_hue_index(
	int space)
{
	if (space == CSS_COLOR_SPACE_HSL || space == CSS_COLOR_SPACE_HWB)
		return 0;
	if (space == CSS_COLOR_SPACE_LCH || space == CSS_COLOR_SPACE_OKLCH)
		return 2;
	return -1;
}

/*
 * Mixes two colors (each its encoded sRGB channels and its alpha) at a share of the way from the first to the second, in
 * a space with the alpha premultiplied (a hue is not), and gives the mix in encoded sRGB, not clipped.  A hue that means
 * nothing on one side takes the other's, and the hue interpolation method moves one of the hues by a turn.
 */
void
css_color_interpolate(
	int space,
	int hue,
	const double from[4],
	const double to[4],
	double share,
	double out[4])
{
	double channels[2][4];
	int hue_index;
	int side;
	int index;

	/* Both colors in the space. */
	memcpy(channels[0], from, sizeof(channels[0]));
	memcpy(channels[1], to, sizeof(channels[1]));
	for (side = 0; side < 2; side++)
		css_color_from_srgb(space, channels[side]);

	/* A hue that means nothing on both sides is zero, and turns as the method says. */
	hue_index = css_color_hue_index(space);
	if (hue_index >= 0 && isnan(channels[0][hue_index]) && isnan(channels[1][hue_index])) {
		channels[0][hue_index] = 0.0;
		channels[1][hue_index] = 0.0;
	}

	/* Mixed there. */
	css_color_mix_channels(space, hue, channels, share, out);

	/* A component missing on both sides is zero when drawn. */
	for (index = 0; index < 4; index++) {
		if (isnan(out[index]))
			out[index] = 0.0;
	}

	/* Back to sRGB. */
	css_color_to_srgb(space, out);
}

/*
 * Mixes two colors already in a space, a share of the way from the first to the second, with the alpha premultiplied (a hue
 * is not).  A missing (NaN) component takes the other's, and one missing on both sides is NaN in the mix; a missing alpha
 * of both multiplies as 1.  The hue interpolation method moves one of the hues by a turn.
 */
void
css_color_mix_channels(
	int space,
	int hue,
	double channels[2][4],
	double share,
	double out[4])
{
	double mixed[2][4];
	double alpha[2];
	double total;
	double delta;
	int hue_index;
	int side;
	int index;

	/* A component missing on one side takes the other's; the channels are left as they were. */
	for (side = 0; side < 2; side++) {
		for (index = 0; index < 4; index++) {
			mixed[side][index] = channels[side][index];
			if (isnan(mixed[side][index]))
				mixed[side][index] = channels[1 - side][index];
		}
	}

	/* The hue moves by a turn as the method says. */
	hue_index = css_color_hue_index(space);
	if (hue_index >= 0 && !isnan(mixed[0][hue_index])) {
		delta = mixed[1][hue_index] - mixed[0][hue_index];
		if ((hue == CSS_HUE_SHORTER && delta > 180.0) || (hue == CSS_HUE_LONGER && delta > 0.0 && delta < 180.0) ||
		    (hue == CSS_HUE_DECREASING && delta > 0.0))
			mixed[0][hue_index] += 360.0;
		else if ((hue == CSS_HUE_SHORTER && delta < -180.0) || (hue == CSS_HUE_LONGER && delta > -180.0 && delta <= 0.0) ||
		    (hue == CSS_HUE_INCREASING && delta < 0.0))
			mixed[1][hue_index] += 360.0;
	}

	/* The alpha, 1 for the weighing when both miss it. */
	for (side = 0; side < 2; side++) {
		alpha[side] = mixed[side][3];
		if (isnan(alpha[side]))
			alpha[side] = 1.0;
	}
	total = alpha[0] * (1.0 - share) + alpha[1] * share;

	/* The mix of the premultiplied channels (the hue is not premultiplied), then the alpha divided out. */
	for (index = 0; index < 3; index++) {
		if (index == hue_index) {
			out[index] = mixed[0][index] * (1.0 - share) + mixed[1][index] * share;
			continue;
		}
		out[index] = mixed[0][index] * alpha[0] * (1.0 - share) + mixed[1][index] * alpha[1] * share;
		if (total > 0.0)
			out[index] /= total;
	}

	/* The alpha of the mix, missing when both miss it. */
	out[3] = total;
	if (isnan(mixed[0][3]))
		out[3] = NAN;
}

/* Packs a color to 8-bit sRGB (0xAARRGGBB), each channel clipped to the gamut. */
uint32_t
css_color_pack(
	const struct css_color *color)
{
	uint32_t packed;
	double value;
	int index;

	if (color->current)
		return CSS_CURRENT_COLOR;
	packed = 0;
	for (index = 0; index < 4; index++) {
		value = index < 3 ? color->c[index] : color->alpha;
		if (!isfinite(value) || value < 0.0)
			value = 0.0;
		if (value > 1.0)
			value = 1.0;
		packed |= (uint32_t)(value * 255.0 + 0.5) << (index < 3 ? 16 - 8 * index : 24);
	}

	/* Avoids colliding with the currentcolor sentinel on a non-keyword transparent color. */
	packed = css_color_avoid_sentinel(packed);

	/* Reports the packed color. */
	return packed;
}

/* Unpacks 8-bit sRGB (0xAARRGGBB) to a color; CSS_CURRENT_COLOR is currentcolor. */
void
css_color_unpack(
	uint32_t packed,
	struct css_color *color)
{
	memset(color, 0, sizeof(*color));
	if (packed == CSS_CURRENT_COLOR) {
		color->current = 1;
		return;
	}
	color->c[0] = ((packed >> 16) & 0xffU) / 255.0;
	color->c[1] = ((packed >> 8) & 0xffU) / 255.0;
	color->c[2] = (packed & 0xffU) / 255.0;
	color->alpha = ((packed >> 24) & 0xffU) / 255.0;
}
