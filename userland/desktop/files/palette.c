/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The colours of Files.  They are libkeiland's theme (kl_theme_default),
 * which follows the desktop's appearance, its accent and the colours the
 * compositor tells, so that the window looks as every other does.  Only what
 * the theme has no name for is Files' own: a panel's rim on the glass, a
 * button, a card's inner ground and a progress bar's rail, which move with the
 * desktop's ground (kl_theme_follow), and a heading's ink.  The text on every
 * ground keeps a contrast of 4.5 or more.
 */

#include "files.h"

#include <keiland/keiland.h>

/*
 * The set in use, written by fm_palette_set and fm_palette_take (the main
 * thread alone writes it); it has no colours before the first of them.
 */
static struct fm_palette palette_now;

/* The set in use, as the interface reads it. */
const struct fm_palette *fm_palette = &palette_now;

/*
 * Makes the set the theme's of now: the light one until the compositor tells
 * the appearance, and again whenever that changes.
 */
void
fm_palette_set(
	void)
{
	const struct kl_theme *theme;

	/* The window's grounds, its panels and the veils on the glass. */
	theme = kl_theme_default();
	palette_now.background_top = theme->ground_top;
	palette_now.background_bottom = theme->ground_bottom;
	palette_now.panel = theme->panel;
	palette_now.panel_edge = theme->panel_edge;
	palette_now.panel_rim = kl_theme_follow(KL_RGBA(0xffffff, 170), KL_RGBA(0x3a404b, 170));
	palette_now.sidebar = theme->sidebar;
	palette_now.glass_sidebar = theme->glass_sidebar;
	palette_now.glass_content = theme->glass_content;
	palette_now.shadow = theme->shadow;

	/* The text and the icons; a heading is a little quieter than the text. */
	palette_now.text = theme->text;
	palette_now.text_secondary = theme->text_secondary;
	palette_now.text_faint = theme->text_faint;
	palette_now.title = kl_theme_choose(KL_RGB(0x2e3a4c), KL_RGB(0xdde3ec));
	palette_now.icon = theme->icon;

	/* What is chosen or under the pointer, a folder, and a line between two parts. */
	palette_now.accent = theme->accent;
	palette_now.selection = theme->selection;
	palette_now.selection_inactive = theme->selection_inactive;
	palette_now.hover = theme->hover;
	palette_now.folder = theme->folder;
	palette_now.separator = theme->separator;

	/* The controls' grounds; a tile behind an icon is a card. */
	palette_now.button = kl_theme_follow(KL_RGB(0xeef1f6), KL_RGB(0x383e4a));
	palette_now.button_lit = kl_theme_follow(KL_RGB(0xe2e7ef), KL_RGB(0x434b58));
	palette_now.inner = kl_theme_follow(KL_RGB(0xf4f6fa), KL_RGB(0x2a2f38));
	palette_now.tile = theme->card;
	palette_now.rail = kl_theme_follow(KL_RGB(0xe6ebf2), KL_RGB(0x3f4652));

	/* The ink on the accent, and the accent as text. */
	palette_now.accent_ink = theme->accent_ink;
	palette_now.accent_text = theme->accent_text;
}

/*
 * Makes the set the theme's of now with an accent's colours (the desktop's
 * icons, which stay light and do not follow the appearance, take the accent's
 * light colours this way).
 */
void
fm_palette_take(
	const struct kl_accent *values)
{
	/* The theme's set, and the accent's colours over its own. */
	fm_palette_set();
	palette_now.accent = values->accent;
	palette_now.selection = values->selection;
	palette_now.accent_ink = values->ink;
	palette_now.accent_text = values->text;
}
