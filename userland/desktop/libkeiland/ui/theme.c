/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The theme of the library: the Kei look's colours and sizes, the values
 * the file manager's specification set (plan/ws071/spec.md, Files'
 * files.h) and Settings' (plan/ws089, settings.h and widgets.c: the cards,
 * the controls, the switches), so that every widget drawn with it matches
 * Files and Settings.  The accent, the selection, the ink on the accent and
 * the accent as text come from the accent the user chose (ws179-p001,
 * artwork/accent.h); the tables below hold blue's.
 *
 * The compositor tells the ground, a card and its edge, and the two texts
 * (appearance.c); the tables' values of them are the ones it tells unless
 * the desktop's colours are others (artwork/theme-colors.h).  The theme's
 * other grounds, its controls and its quiet marks are the library's own, and
 * move with the ground: each channel by as much as the ground told differs
 * from the table's.  With the table's ground told nothing moves.
 */

#include <keiland/keiland.h>

#include "internal.h"

#include "../../artwork/accent.h"
#include "../../artwork/theme-colors.h"

/*
 * The light theme, the program's until the compositor tells the dark
 * appearance (ws089-p017).
 */
static const struct kl_theme theme_light = {
	KA_LIGHT_GROUND,		/* ground_top */
	KL_RGB(0xe6ebf3),		/* ground_bottom */
	KL_RGB(0xffffff),		/* panel */
	KL_RGB(0xe2e7ef),		/* panel_edge */
	KL_RGBA(0x1f3a66, 34),		/* shadow */
	KL_RGBA(0xffffff, 40),		/* glass_sidebar */
	KL_RGBA(0xffffff, 60),		/* glass_content */
	KL_RGBA(0xffffff, 120),	/* sidebar */
	KA_LIGHT_TEXT,			/* text */
	KA_LIGHT_TEXT_SECONDARY,	/* text_secondary */
	KL_RGB(0xa3abb8),		/* text_faint */
	KL_RGB(0x46526a),		/* icon */
	KL_RGB(0x2f7cf6),		/* accent */
	KL_RGBA(0x2f7cf6, 40),		/* selection */
	KL_RGBA(0x7a8699, 38),		/* selection_inactive */
	KL_RGBA(0x5a6b85, 18),		/* hover */
	KL_RGB(0xe8ecf2),		/* separator */
	KL_RGB(0x5aa2f5),		/* folder */
	KL_RGB(0xe5484d),		/* danger */
	16.0f,				/* card_radius */
	8.0f,				/* control_radius */
	28,				/* row_height */
	13U,				/* text_body */
	12U,				/* text_small */
	15U,				/* text_title */
	KA_LIGHT_CARD,			/* card */
	KA_LIGHT_EDGE,			/* card_edge */
	KL_RGBA(0x8a96aa, 60),		/* row_separator */
	KL_RGBA(0xffffff, 225),	/* control */
	KL_RGBA(0x8a96aa, 70),		/* control_edge */
	KL_RGB(0xc9d1dc),		/* track */
	KL_RGB(0x2fb45a),		/* good */
	KL_RGB(0xe0533d),		/* bad */
	32,				/* control_height */
	44,				/* switch_width */
	24,				/* switch_height */
	KL_RGB(0xffffff),		/* accent_ink */
	KL_RGB(0x2f7cf6)		/* accent_text */
};

/*
 * The dark theme: the light one's greys turned over -- a dark ground and
 * cards, light text -- with the accent, the selection, the folder and the
 * news kept; the sizes are the light theme's.  Its text on its panel, its
 * cards and its controls keeps a contrast of 4.5 or more.
 *
 * Its grounds are the black of the desktop's system bar: opaque ones lie
 * between the bar's darkest colour (0x191e27, at its ends) and its lightest
 * (0x292e36, in its middle), and what is drawn on the compositor's glass is a
 * faint white, as the bar's lighter middle is, never a black that would make
 * the window darker than the bar.  Cards and controls are lighter than the
 * ground in this order.
 */
static const struct kl_theme theme_dark = {
	KA_DARK_GROUND,			/* ground_top */
	KL_RGB(0x1b1f27),		/* ground_bottom */
	KL_RGB(0x23272f),		/* panel */
	KL_RGB(0x343a45),		/* panel_edge */
	KL_RGBA(0x000000, 70),		/* shadow */
	KL_RGBA(0xffffff, 14),		/* glass_sidebar */
	KL_RGBA(0xffffff, 9),		/* glass_content */
	KL_RGBA(0x1f232b, 120),	/* sidebar */
	KA_DARK_TEXT,			/* text */
	KA_DARK_TEXT_SECONDARY,		/* text_secondary */
	KL_RGB(0x747e8c),		/* text_faint */
	KL_RGB(0xc1c9d6),		/* icon */
	KL_RGB(0x2f7cf6),		/* accent */
	KL_RGBA(0x2f7cf6, 70),		/* selection */
	KL_RGBA(0x8a96aa, 50),		/* selection_inactive */
	KL_RGBA(0xffffff, 18),		/* hover */
	KL_RGB(0x2e333c),		/* separator */
	KL_RGB(0x5aa2f5),		/* folder */
	KL_RGB(0xe5484d),		/* danger */
	16.0f,				/* card_radius */
	8.0f,				/* control_radius */
	28,				/* row_height */
	13U,				/* text_body */
	12U,				/* text_small */
	15U,				/* text_title */
	KA_DARK_CARD,			/* card */
	KA_DARK_EDGE,			/* card_edge */
	KL_RGBA(0x8a96aa, 50),		/* row_separator */
	KL_RGBA(0x383e4a, 225),	/* control */
	KL_RGBA(0x8a96aa, 80),		/* control_edge */
	KL_RGB(0x565e6b),		/* track */
	KL_RGB(0x2fb45a),		/* good */
	KL_RGB(0xe0533d),		/* bad */
	32,				/* control_height */
	44,				/* switch_width */
	24,				/* switch_height */
	KL_RGB(0xffffff),		/* accent_ink */
	KL_RGB(0x82b5ff)		/* accent_text */
};

/*
 * The theme handed out: a copy of the light or the dark one, made when
 * first asked for and again when the appearance changes, so that the
 * pointer applications keep shows the appearance of now.
 */
static struct kl_theme theme_now;
static int theme_made;

/*
 * How far the ground told last is from the table's of its appearance: red,
 * green and blue, from -255 to 255.  It is written with the theme handed
 * out, and what moves with the ground is moved by it.
 */
static int theme_shift[3];

static void theme_shift_set(kl_color table, kl_color told);
static kl_color theme_moved(kl_color color);

/*
 * Reports the theme applications draw with: the light one, or the dark
 * one once the compositor told the dark appearance (appearance.c).
 */
const struct kl_theme *
kl_theme_default(void)
{
	/* The light theme until an appearance is told. */
	if (!theme_made) {
		theme_now = theme_light;
		theme_made = 1;
	}

	/* Succeeded. */
	return &theme_now;
}

/*
 * Makes the theme handed out the appearance's (KL_APPEARANCE_*; any other
 * value is light) with an accent's colours (KL_ACCENT_*; past the last is
 * blue) and the library's own colours, for a system that tells none.
 */
void
keiui_theme_set(
	unsigned appearance,
	unsigned accent)
{
	uint32_t colors[KA_COLORS];

	/* The table's colours, as if they were told. */
	ka_theme_colors(appearance, colors);
	keiui_theme_apply(appearance, accent, colors);
}

/*
 * Makes the theme handed out the appearance's with an accent's colours and
 * the colours the compositor told, one of each role (KA_COLOR_*).
 */
void
keiui_theme_apply(
	unsigned appearance,
	unsigned accent,
	const uint32_t *colors)
{
	/* The appearance's theme, with the accent's colours. */
	keiui_theme_with(appearance, accent, &theme_now);

	/* How far the ground told is from this theme's. */
	theme_shift_set(theme_now.ground_top, colors[KA_COLOR_GROUND]);

	/* The colours told; the ground and the text are opaque whatever was told. */
	theme_now.ground_top = 0xff000000U | colors[KA_COLOR_GROUND];
	theme_now.card = colors[KA_COLOR_CARD];
	theme_now.card_edge = colors[KA_COLOR_EDGE];
	theme_now.text = 0xff000000U | colors[KA_COLOR_TEXT];
	theme_now.text_secondary = 0xff000000U | colors[KA_COLOR_TEXT_SECONDARY];

	/* The other grounds move with it. */
	theme_now.ground_bottom = theme_moved(theme_now.ground_bottom);
	theme_now.panel = theme_moved(theme_now.panel);
	theme_now.panel_edge = theme_moved(theme_now.panel_edge);
	theme_now.sidebar = theme_moved(theme_now.sidebar);

	/* The controls and the quiet marks keep their distance from the ground. */
	theme_now.text_faint = theme_moved(theme_now.text_faint);
	theme_now.icon = theme_moved(theme_now.icon);
	theme_now.hover = theme_moved(theme_now.hover);
	theme_now.separator = theme_moved(theme_now.separator);
	theme_now.control = theme_moved(theme_now.control);
	theme_now.track = theme_moved(theme_now.track);
	theme_made = 1;
}

/*
 * Writes the theme of an appearance with an accent's colours (for the
 * theme handed out, and for the library's tests).
 */
void
keiui_theme_with(
	unsigned appearance,
	unsigned accent,
	struct kl_theme *theme)
{
	struct kl_accent values;

	/* The appearance's theme. */
	*theme = theme_light;
	if (appearance == KL_APPEARANCE_DARK)
		*theme = theme_dark;

	/* The accent's colours over its blue. */
	kl_accent_values(accent, appearance, &values);
	theme->accent = values.accent;
	theme->selection = values.selection;
	theme->accent_ink = values.ink;
	theme->accent_text = values.text;
}

/*
 * Writes an accent's colours in an appearance (keiland.h).
 */
void
kl_accent_values(
	unsigned accent,
	unsigned appearance,
	struct kl_accent *values)
{
	struct ka_accent table;

	/* The shared table's row. */
	ka_accent_values(accent, appearance, &table);
	values->accent = table.accent;
	values->ink = table.ink;
	values->text = table.text;
	values->selection = table.selection;
}

/*
 * The light theme or the dark one, for the library's tests of the
 * contrast (NULL for an unknown appearance).
 */
const struct kl_theme *
keiui_theme_of(
	unsigned appearance)
{
	/* The light theme. */
	if (appearance == KL_APPEARANCE_LIGHT)
		return &theme_light;

	/* The dark theme. */
	if (appearance == KL_APPEARANCE_DARK)
		return &theme_dark;

	/* None. */
	return NULL;
}

/*
 * Chooses a program's colour by the appearance told last (keiland.h).
 */
kl_color
kl_theme_choose(
	kl_color light,
	kl_color dark)
{
	unsigned appearance;

	/* The dark colour in the dark appearance. */
	appearance = kl_appearance_get(NULL);
	if (appearance == KL_APPEARANCE_DARK)
		return dark;

	/* The light one otherwise. */
	return light;
}

/*
 * Chooses a program's own ground by the appearance told last, and moves it
 * with the desktop's ground (keiland.h).
 */
kl_color
kl_theme_follow(
	kl_color light,
	kl_color dark)
{
	kl_color chosen;
	kl_color moved;

	/* The appearance's colour. */
	chosen = kl_theme_choose(light, dark);

	/* As far from the ground told as it is from the table's. */
	moved = theme_moved(chosen);
	return moved;
}

/* Keeps how far each channel of the ground told is from the table's. */
static void
theme_shift_set(
	kl_color table,
	kl_color told)
{
	/* Red, green and blue; the opacity does not count. */
	theme_shift[0] = (int)((told >> 16) & 0xffU) - (int)((table >> 16) & 0xffU);
	theme_shift[1] = (int)((told >> 8) & 0xffU) - (int)((table >> 8) & 0xffU);
	theme_shift[2] = (int)(told & 0xffU) - (int)(table & 0xffU);
}

/* Moves a colour as the ground told moved, each channel no further than 0 and 255; its opacity stays. */
static kl_color
theme_moved(
	kl_color color)
{
	kl_color moved;
	unsigned index;
	unsigned down;
	int channel;

	/* The opacity as it is. */
	moved = color & 0xff000000U;

	/* Red, green and blue. */
	for (index = 0U; index < 3U; index++) {
		down = 16U - 8U * index;
		channel = (int)((color >> down) & 0xffU) + theme_shift[index];
		if (channel < 0)
			channel = 0;
		if (channel > 255)
			channel = 255;
		moved |= (kl_color)channel << down;
	}

	/* The colour moved. */
	return moved;
}
