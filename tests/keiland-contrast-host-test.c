/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the contrast of the text in the light and the dark
 * appearance's colours (WCAG 2: 4.5 or more).  Each pair is a text colour on
 * its ground as the program draws it: a translucent ground laid over what is
 * under it (sRGB, as the canvas blends), down to the compositor's glass at
 * its worst for the appearance -- the white glass at its least brightness
 * (GLASS_LEAST_LUMA 0.85) under dark text, the dark glass at its most
 * (GLASS_MOST_LUMA 0.15) under light text
 * (userland/desktop/wayland/shaders/panel.frag).
 *
 * The colours are the programs' own, compiled in: libkeiland's theme
 * (ui/theme.c), and what Settings (settings/palette.c) and Files
 * (files/palette.c) make of it.  The faint text is counted where a field's
 * words in place of what is typed are drawn, on libkeiland's panel and cards;
 * elsewhere it is inactive items, which WCAG exempts.
 *
 * cc -std=gnu17 -D_GNU_SOURCE -Wall -Wextra -Werror -I. -Iapps/keiland/include \
 *    -Ibuild/keiland-linux/include tests/keiland-contrast-host-test.c \
 *    userland/desktop/libkeiland/ui/theme.c userland/desktop/settings/palette.c \
 *    userland/desktop/files/palette.c -o <out> -lm && <out>
 */

#include <keiland/keiland.h>

#include "userland/desktop/libkeiland/ui/internal.h"
#include "userland/desktop/settings/settings.h"
#include "userland/desktop/files/files.h"

#include <math.h>
#include <stdio.h>

/* The least contrast of text, and the glass's brightness at its worst for each appearance. */
#define CONTRAST_LEAST		4.5
#define CONTRAST_GLASS_LIGHT	0.85
#define CONTRAST_GLASS_DARK	0.15

/* A colour as three channels of 0 to 1. */
struct contrast_rgb {
	double r;
	double g;
	double b;
};

static struct contrast_rgb contrast_glass(unsigned appearance);
static struct contrast_rgb contrast_over(uint32_t color, struct contrast_rgb under);
static double contrast_luminance(struct contrast_rgb color);
static double contrast_channel(double value);
static void contrast_check(const char *name, unsigned appearance, uint32_t text, struct contrast_rgb ground);

/* The appearance the check is at, which libkeiland asks for. */
static unsigned contrast_appearance = KL_APPEARANCE_LIGHT;

/* How many pairs were measured and how many fell short. */
static unsigned contrast_pairs;
static unsigned contrast_failures;

/* Measures every pair in both appearances. */
int
main(void)
{
	const struct kl_theme *theme;
	const struct se_palette *se;
	const struct fm_palette *fm;
	struct contrast_rgb glass;
	struct contrast_rgb ground;
	struct contrast_rgb card;
	unsigned appearance;

	/* The light appearance, then the dark one. */
	for (appearance = KL_APPEARANCE_LIGHT; appearance <= KL_APPEARANCE_DARK; appearance++) {
		glass = contrast_glass(appearance);

		/* libkeiland's theme: on its panel, on a card on its ground, on a control on the card, and on its glass veils. */
		contrast_appearance = appearance;
		keiui_theme_set(appearance, KL_ACCENT_BLUE);
		theme = kl_theme_default();
		ground = contrast_over(theme->panel, glass);
		contrast_check("kl panel text", appearance, theme->text, ground);
		contrast_check("kl panel text_secondary", appearance, theme->text_secondary, ground);
		contrast_check("kl panel text_faint", appearance, theme->text_faint, contrast_over(theme->panel, glass));
		contrast_check("kl panel icon", appearance, theme->icon, ground);
		card = contrast_over(theme->card, contrast_over(theme->ground_top, glass));
		contrast_check("kl card text", appearance, theme->text, card);
		contrast_check("kl card text_secondary", appearance, theme->text_secondary, card);
		contrast_check("kl card text_faint", appearance, theme->text_faint, card);
		contrast_check("kl control text", appearance, theme->text, contrast_over(theme->control, card));
		ground = contrast_over(theme->glass_content, glass);
		contrast_check("kl glass_content text", appearance, theme->text, ground);
		contrast_check("kl glass_content text_secondary", appearance, theme->text_secondary, ground);
		ground = contrast_over(theme->glass_sidebar, glass);
		contrast_check("kl glass_sidebar text", appearance, theme->text, ground);
		contrast_check("kl glass_sidebar text_secondary", appearance, theme->text_secondary, ground);
		contrast_check("kl selection text", appearance, theme->text, contrast_over(theme->selection, ground));

		/* Settings: the list of pages, the page, a card on it, a control, a field and a tile. */
		se_palette_set();
		se = se_palette;
		ground = contrast_over(se->glass_sidebar, glass);
		contrast_check("se sidebar text", appearance, se->text, ground);
		contrast_check("se sidebar text_secondary", appearance, se->text_secondary, ground);
		contrast_check("se sidebar selected", appearance, se->text, contrast_over(se->selection, ground));
		ground = contrast_over(se->glass_page, glass);
		contrast_check("se page text", appearance, se->text, ground);
		contrast_check("se page text_secondary", appearance, se->text_secondary, ground);
		card = contrast_over(se->card, ground);
		contrast_check("se card text", appearance, se->text, card);
		contrast_check("se card text_secondary", appearance, se->text_secondary, card);
		contrast_check("se card title", appearance, se->title, card);
		contrast_check("se control text", appearance, se->text, contrast_over(se->control, card));
		contrast_check("se field text", appearance, se->text, contrast_over(se->field, card));
		contrast_check("se tile text", appearance, se->text, contrast_over(se->tile, ground));
		contrast_check("se tile hover text", appearance, se->text, contrast_over(se->tile_hover, ground));
		contrast_check("se tile text_secondary", appearance, se->text_secondary, contrast_over(se->tile, ground));

		/* Files: the panel, the glass veils, a button, a card's inner ground and an icon's tile. */
		fm_palette_set();
		fm = fm_palette;
		contrast_check("fm panel text", appearance, fm->text, contrast_over(fm->panel, glass));
		contrast_check("fm panel text_secondary", appearance, fm->text_secondary, contrast_over(fm->panel, glass));
		ground = contrast_over(fm->glass_sidebar, glass);
		contrast_check("fm sidebar text", appearance, fm->text, ground);
		contrast_check("fm sidebar text_secondary", appearance, fm->text_secondary, ground);
		contrast_check("fm sidebar selected", appearance, fm->text, contrast_over(fm->selection, ground));
		ground = contrast_over(fm->glass_content, glass);
		contrast_check("fm content text", appearance, fm->text, ground);
		contrast_check("fm content text_secondary", appearance, fm->text_secondary, ground);
		contrast_check("fm content selected", appearance, fm->text, contrast_over(fm->selection, ground));
		contrast_check("fm button text", appearance, fm->text, contrast_over(fm->button, ground));
		contrast_check("fm button lit text", appearance, fm->text, contrast_over(fm->button_lit, ground));
		contrast_check("fm inner text", appearance, fm->text, contrast_over(fm->inner, ground));
		contrast_check("fm title", appearance, fm->title, contrast_over(fm->panel, glass));
	}

	/* The result. */
	printf("keiland-contrast pairs=%u failures=%u\n", contrast_pairs, contrast_failures);
	if (contrast_failures != 0U) {
		printf("keiland-contrast FAIL\n");
		return 1;
	}

	/* Every pair is enough. */
	printf("keiland-contrast PASS\n");
	return 0;
}

/* The compositor's glass at its worst for the appearance's text: grey of the brightness limit. */
static struct contrast_rgb
contrast_glass(
	unsigned appearance)
{
	struct contrast_rgb glass;

	/* The white glass's least brightness, or the dark glass's most. */
	glass.r = CONTRAST_GLASS_LIGHT;
	if (appearance == KL_APPEARANCE_DARK)
		glass.r = CONTRAST_GLASS_DARK;
	glass.g = glass.r;
	glass.b = glass.r;
	return glass;
}

/* Lays a colour (its opacity in the top byte) over another. */
static struct contrast_rgb
contrast_over(
	uint32_t color,
	struct contrast_rgb under)
{
	struct contrast_rgb result;
	double alpha;

	/* Each channel mixed by the opacity. */
	alpha = (double)((color >> 24) & 0xffU) / 255.0;
	result.r = alpha * (double)((color >> 16) & 0xffU) / 255.0 + (1.0 - alpha) * under.r;
	result.g = alpha * (double)((color >> 8) & 0xffU) / 255.0 + (1.0 - alpha) * under.g;
	result.b = alpha * (double)(color & 0xffU) / 255.0 + (1.0 - alpha) * under.b;
	return result;
}

/* The relative luminance (WCAG 2). */
static double
contrast_luminance(
	struct contrast_rgb color)
{
	double red;
	double green;
	double blue;

	/* The linear channels, weighted. */
	red = contrast_channel(color.r);
	green = contrast_channel(color.g);
	blue = contrast_channel(color.b);
	return 0.2126 * red + 0.7152 * green + 0.0722 * blue;
}

/* One sRGB channel made linear. */
static double
contrast_channel(
	double value)
{
	/* The straight part near black. */
	if (value <= 0.04045)
		return value / 12.92;

	/* The curve. */
	return pow((value + 0.055) / 1.055, 2.4);
}

/* Measures one text colour on its ground and counts it. */
static void
contrast_check(
	const char *name,
	unsigned appearance,
	uint32_t text,
	struct contrast_rgb ground)
{
	struct contrast_rgb ink;
	double light;
	double dark;
	double contrast;
	double swap;
	const char *look;
	const char *verdict;

	/* The text's luminance and the ground's, the lighter first. */
	ink = contrast_over(text | 0xff000000U, ground);
	light = contrast_luminance(ink);
	dark = contrast_luminance(ground);
	if (dark > light) {
		swap = light;
		light = dark;
		dark = swap;
	}

	/* The ratio, and whether it is enough. */
	contrast = (light + 0.05) / (dark + 0.05);
	contrast_pairs++;
	verdict = "ok";
	if (contrast < CONTRAST_LEAST) {
		contrast_failures++;
		verdict = "FAIL";
	}

	/* The line. */
	look = "light";
	if (appearance == KL_APPEARANCE_DARK)
		look = "dark";
	printf("keiland-contrast %s %s contrast=%.2f %s\n", look, name, contrast, verdict);
}

/* The appearance libkeiland asks for (appearance.c), played: the one the check is at. */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;

	/* The appearance. */
	return contrast_appearance;
}
