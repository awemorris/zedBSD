/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The colours of the desktop's theme that the compositor tells the
 * applications (kl_theme_v1), and the black of its own dark glass.
 *
 * The one table lives here, in a header both sides include: the compositor
 * sends these values, and libkeiland's theme has the same ones for a
 * compositor that does not tell them.  The compositor does not call into
 * libkeiland for them.
 *
 * A colour belongs to a role: the window's ground, a card on it, the card's
 * edge, the text, and the quieter text.  Every other colour of the theme is
 * libkeiland's own and moves with the ground (libkeiland/ui/theme.c).
 * Colours are 0xAARRGGBB, not premultiplied.
 */

#ifndef KEILAND_ARTWORK_THEME_COLORS_H
#define KEILAND_ARTWORK_THEME_COLORS_H

#include <stdint.h>

/* The roles (the same numbers as KL_THEME_V1_COLOR_*), and how many there are. */
#define KA_COLOR_GROUND			0U
#define KA_COLOR_CARD			1U
#define KA_COLOR_EDGE			2U
#define KA_COLOR_TEXT			3U
#define KA_COLOR_TEXT_SECONDARY		4U
#define KA_COLORS			5U

/* The light appearance's colours. */
#define KA_LIGHT_GROUND			0xffeef2f7U
#define KA_LIGHT_CARD			0x96ffffffU
#define KA_LIGHT_EDGE			0xbeffffffU
#define KA_LIGHT_TEXT			0xff1e2632U
#define KA_LIGHT_TEXT_SECONDARY		0xff56606fU

/*
 * The dark appearance's colours.  The ground is the system bar's black as
 * the bar shows it over the desktop: between its darkest colour (0x191e27,
 * at its ends) and its lightest (0x292e36, in its middle).
 */
#define KA_DARK_GROUND			0xff1f232bU
#define KA_DARK_CARD			0x96363c47U
#define KA_DARK_EDGE			0xbe464d59U
#define KA_DARK_TEXT			0xffe9edf3U
#define KA_DARK_TEXT_SECONDARY		0xffa9b2bfU

/*
 * The dark glass of the system bar: its bluish black and how much of the
 * scene it covers, from 0 to 1.  The dark appearance's windows, title bars
 * and popups stand on the same glass (wayland/glass.c), so that the desktop
 * has one black; the dark ground above is what an application draws where it
 * has no glass.
 */
#define KA_BAR_RED			0.07f
#define KA_BAR_GREEN			0.094f
#define KA_BAR_BLUE			0.14f
#define KA_BAR_ALPHA			0.64f

/*
 * Writes the colours of every role in an appearance (1 is dark, any other
 * value is light, as KL_APPEARANCE_* are) by the role's number.
 */
static inline void
ka_theme_colors(
	unsigned appearance,
	uint32_t *colors)
{
	/* The dark appearance's. */
	if (appearance == 1U) {
		colors[KA_COLOR_GROUND] = KA_DARK_GROUND;
		colors[KA_COLOR_CARD] = KA_DARK_CARD;
		colors[KA_COLOR_EDGE] = KA_DARK_EDGE;
		colors[KA_COLOR_TEXT] = KA_DARK_TEXT;
		colors[KA_COLOR_TEXT_SECONDARY] = KA_DARK_TEXT_SECONDARY;
		return;
	}

	/* The light appearance's. */
	colors[KA_COLOR_GROUND] = KA_LIGHT_GROUND;
	colors[KA_COLOR_CARD] = KA_LIGHT_CARD;
	colors[KA_COLOR_EDGE] = KA_LIGHT_EDGE;
	colors[KA_COLOR_TEXT] = KA_LIGHT_TEXT;
	colors[KA_COLOR_TEXT_SECONDARY] = KA_LIGHT_TEXT_SECONDARY;
}

#endif
