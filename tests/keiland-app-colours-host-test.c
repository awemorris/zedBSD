/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the colours of their own that applications have beside the
 * theme's: Calendar's, Music's and Phone's grounds and cards, Calendar's text
 * of Sundays and Saturdays, and the warning of libkeiland's choosers.
 *
 * It checks that the text has a contrast of 4.5 or more (WCAG 2) on the
 * ground it is drawn on, in the light and the dark appearance; that the
 * grounds are the colours they are meant to be while the desktop has
 * libkeiland's own colours; and that they move with the desktop's ground when
 * it is another, as the theme's own do.
 *
 * Build and run it with tests/keiland-app-colours-host-test.sh, which cuts
 * the macros out of the sources.  The last line is "keiland-app-colours: PASS".
 */

#include <keiland/keiland.h>

#include "userland/desktop/artwork/theme-colors.h"
#include "userland/desktop/libkeiland/ui/internal.h"

#include "app-colours.h"

#include <math.h>
#include <stdio.h>

/* The least contrast of text. */
#define CONTRAST_LEAST	4.5

/* How many grounds the applications have of their own. */
#define GROUNDS		12U

/* One ground: what it is, and its colour in the light and the dark appearance with libkeiland's own colours. */
struct ground {
	const char *name;
	kl_color light;
	kl_color dark;
};

/* The grounds, in the order of ground_color(). */
static const struct ground grounds[GROUNDS] = {
	{ "calendar ground top", 0xffeef4fdU, 0xff1f232bU },
	{ "calendar ground bottom", 0xffdde8f8U, 0xff1b1f27U },
	{ "calendar card", 0xeeffffffU, 0xee262b34U },
	{ "calendar kind on glass", 0x6effffffU, 0x6e2a2f38U },
	{ "calendar surface", 0xffffffffU, 0xff23272fU },
	{ "music surface", 0xffffffffU, 0xff23272fU },
	{ "music sidebar", 0xfff4f6f9U, 0xff1f232aU },
	{ "phone surface", 0xffffffffU, 0xff23272fU },
	{ "phone sidebar", 0xfff4f6f9U, 0xff1f232aU },
	{ "phone incoming", 0xffedf1f6U, 0xff2f3540U },
	{ "phone card", 0xfff7f8faU, 0xff2a2f38U },
	{ "phone card on glass", 0xaaffffffU, 0xaa2a2f38U }
};

/* The appearance that libkeiland asks for. */
static unsigned appearance_now = KL_APPEARANCE_LIGHT;

/* How many checks ran and how many did not hold. */
static unsigned checks;
static unsigned failures;

static kl_color ground_color(unsigned index);
static void check_grounds(unsigned appearance);
static void check_moved(unsigned appearance);
static void check_texts(unsigned appearance);
static void contrast(const char *name, kl_color text, kl_color ground);
static kl_color over(kl_color color, kl_color under);
static double luminance(kl_color color);
static double linear(unsigned channel);

/*
 * Runs every check in both appearances.
 */
int
main(
	void)
{
	unsigned appearance;

	/* The light appearance, then the dark one. */
	for (appearance = KL_APPEARANCE_LIGHT; appearance <= KL_APPEARANCE_DARK; appearance++) {
		appearance_now = appearance;
		keiui_theme_set(appearance, KL_ACCENT_BLUE);
		check_grounds(appearance);
		check_texts(appearance);
		check_moved(appearance);
	}

	/* Says how the run ended. */
	printf("keiland-app-colours: %u checks, %u failures\n", checks, failures);
	if (failures != 0U) {
		printf("keiland-app-colours: FAIL\n");
		return 1;
	}

	/* Succeeded: every colour is as it should be. */
	printf("keiland-app-colours: PASS\n");
	return 0;
}

/* Gives the colour of one of the grounds now. */
static kl_color
ground_color(
	unsigned index)
{
	/* The grounds, in the order of the table. */
	switch (index) {
	case 0U:
		return CAL_COLOR_GROUND_TOP;
	case 1U:
		return CAL_COLOR_GROUND_BOTTOM;
	case 2U:
		return CAL_COLOR_CARD;
	case 3U:
		return CAL_COLOR_KIND_GLASS;
	case 4U:
		return CAL_COLOR_SURFACE;
	case 5U:
		return VIEW_COLOR_SURFACE;
	case 6U:
		return VIEW_COLOR_SIDEBAR;
	case 7U:
		return PH_COLOR_SURFACE;
	case 8U:
		return PH_COLOR_SIDEBAR;
	case 9U:
		return PH_COLOR_INCOMING;
	case 10U:
		return PH_COLOR_CARD;
	default:
		return PH_COLOR_CARD_GLASS;
	}
}

/* Compares every ground with its colour while the desktop has libkeiland's own colours. */
static void
check_grounds(
	unsigned appearance)
{
	kl_color expected;
	kl_color color;
	unsigned index;

	/* Each ground. */
	for (index = 0U; index < GROUNDS; index++) {
		expected = grounds[index].light;
		if (appearance == KL_APPEARANCE_DARK)
			expected = grounds[index].dark;

		/* The colour now. */
		color = ground_color(index);
		checks++;
		if (color != expected) {
			failures++;
			printf("FAIL: appearance %u %s: %08x, expected %08x\n", appearance, grounds[index].name, color, expected);
		}
	}
}

/* Tells another ground of the desktop, and checks that every ground moved as far, its opacity kept. */
static void
check_moved(
	unsigned appearance)
{
	uint32_t told[KA_COLORS];
	kl_color before;
	kl_color color;
	kl_color expected;
	unsigned index;

	/* A ground 6 less red, 3 less green and 2 more blue: only a white ground's blue has no room to follow. */
	ka_theme_colors(appearance, told);
	told[KA_COLOR_GROUND] = told[KA_COLOR_GROUND] - 0x060000U - 0x000300U + 0x000002U;
	keiui_theme_apply(appearance, KL_ACCENT_BLUE, told);

	/* Each ground moved as the told one. */
	for (index = 0U; index < GROUNDS; index++) {
		before = grounds[index].light;
		if (appearance == KL_APPEARANCE_DARK)
			before = grounds[index].dark;

		/* A blue of 253 or more ends at 255. */
		expected = before - 0x060000U - 0x000300U;
		if ((before & 0xffU) >= 0xfdU)
			expected |= 0xffU;
		else
			expected += 2U;

		/* The colour now. */
		color = ground_color(index);
		checks++;
		if (color != expected) {
			failures++;
			printf("FAIL: appearance %u %s moved: %08x, expected %08x\n", appearance, grounds[index].name, color, expected);
		}
	}

	/* The colours of libkeiland again. */
	keiui_theme_set(appearance, KL_ACCENT_BLUE);
}

/* Measures the applications' own text on the grounds it is drawn on. */
static void
check_texts(
	unsigned appearance)
{
	kl_color card;
	kl_color glass;

	/* The choosers' warning on its chip. */
	contrast("chooser warning", VIEW_WARNING_TEXT, VIEW_WARNING_GROUND);

	/* Calendar's weekdays over the month, on its card at the ground's darker end. */
	card = over(CAL_COLOR_CARD, CAL_COLOR_GROUND_BOTTOM);
	contrast("calendar Sunday", CAL_COLOR_SUNDAY_TEXT, card);
	contrast("calendar Saturday", CAL_COLOR_SATURDAY_TEXT, card);

	/* The numbers of the days, on the tint of their cells. */
	contrast("calendar Sunday's number", CAL_COLOR_SUNDAY_TEXT, over(CAL_COLOR_SUNDAY, card));
	contrast("calendar Saturday's number", CAL_COLOR_SATURDAY_TEXT, over(CAL_COLOR_SATURDAY, card));

	/* On the glass at its worst for the appearance's text (a grey of 0.85, or of 0.15), under the theme's veil. */
	glass = 0xffd9d9d9U;
	if (appearance == KL_APPEARANCE_DARK)
		glass = 0xff262626U;
	card = over(kl_theme_default()->glass_content, glass);
	contrast("calendar Sunday on glass", CAL_COLOR_SUNDAY_TEXT, over(CAL_COLOR_SUNDAY, card));
	contrast("calendar Saturday on glass", CAL_COLOR_SATURDAY_TEXT, over(CAL_COLOR_SATURDAY, card));
}

/* Measures one text on an opaque ground and counts it. */
static void
contrast(
	const char *name,
	kl_color text,
	kl_color ground)
{
	double light;
	double dark;
	double swap;
	double ratio;

	/* The two luminances, the lighter first. */
	light = luminance(text);
	dark = luminance(ground);
	if (dark > light) {
		swap = light;
		light = dark;
		dark = swap;
	}

	/* The ratio, and whether it is enough. */
	ratio = (light + 0.05) / (dark + 0.05);
	checks++;
	if (ratio < CONTRAST_LEAST) {
		failures++;
		printf("FAIL: appearance %u %s: contrast %.2f\n", appearance_now, name, ratio);
	}
}

/* Lays a colour over an opaque one. */
static kl_color
over(
	kl_color color,
	kl_color under)
{
	kl_color result;
	unsigned opacity;
	unsigned shift;
	unsigned top;
	unsigned bottom;

	/* Mixes each channel by the opacity, rounded. */
	opacity = (color >> 24) & 0xffU;
	result = 0xff000000U;
	for (shift = 0U; shift < 24U; shift += 8U) {
		top = (color >> shift) & 0xffU;
		bottom = (under >> shift) & 0xffU;
		result |= ((top * opacity + bottom * (255U - opacity) + 127U) / 255U) << shift;
	}

	/* The colour seen. */
	return result;
}

/* The relative luminance of a colour (WCAG 2). */
static double
luminance(
	kl_color color)
{
	double red;
	double green;
	double blue;

	/* The linear channels, weighted. */
	red = linear((color >> 16) & 0xffU);
	green = linear((color >> 8) & 0xffU);
	blue = linear(color & 0xffU);
	return 0.2126 * red + 0.7152 * green + 0.0722 * blue;
}

/* One sRGB channel made linear. */
static double
linear(
	unsigned channel)
{
	double value;

	/* The straight part near black. */
	value = (double)channel / 255.0;
	if (value <= 0.04045)
		return value / 12.92;

	/* The curve. */
	return pow((value + 0.055) / 1.055, 2.4);
}

/* The appearance libkeiland asks for (appearance.c), played: the one the check is at. */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;

	/* The appearance. */
	return appearance_now;
}
