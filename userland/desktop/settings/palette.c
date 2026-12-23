/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The colours of Settings.  They are libkeiland's theme (kl_theme_default),
 * which follows the desktop's appearance, its accent and the colours the
 * compositor tells, so that the window looks as every other does.  Only what
 * the theme has no name for is Settings' own: a panel and its edge, a tile, a
 * field, a slider's rail and what a control is faded towards, which move with
 * the desktop's ground (kl_theme_follow), and two inks.  The text on every
 * ground keeps a contrast of 4.5 or more.
 */

#include "settings.h"

/*
 * The set in use, written by se_palette_set (the main thread alone writes
 * it); it has no colours before the first call.
 */
static struct se_palette palette_now;

/* The set in use, as the interface reads it. */
const struct se_palette *se_palette = &palette_now;

/*
 * Makes the set the theme's of now: the light one until the compositor tells
 * the appearance, and again whenever that changes.
 */
void
se_palette_set(
	void)
{
	const struct kl_theme *theme;

	/* The window's ground, a panel on it, and the veils on the glass. */
	theme = kl_theme_default();
	palette_now.background_top = theme->ground_top;
	palette_now.background_bottom = theme->ground_bottom;
	palette_now.panel = kl_theme_follow(KL_RGBA(0xffffff, 150), KL_RGBA(0x262b34, 150));
	palette_now.panel_edge = kl_theme_follow(KL_RGBA(0xffffff, 170), KL_RGBA(0x3a404b, 170));
	palette_now.glass_sidebar = theme->glass_sidebar;
	palette_now.glass_page = theme->glass_content;

	/* A card, and a tile without and with the pointer on it. */
	palette_now.card = theme->card;
	palette_now.card_edge = theme->card_edge;
	palette_now.tile = kl_theme_follow(KL_RGBA(0xf4f7fb, 190), KL_RGBA(0x363c47, 190));
	palette_now.tile_hover = kl_theme_follow(KL_RGBA(0xdfe7f3, 230), KL_RGBA(0x414957, 230));

	/* The text and the icons; a heading is a little quieter than the text. */
	palette_now.text = theme->text;
	palette_now.text_secondary = theme->text_secondary;
	palette_now.text_faint = theme->text_faint;
	palette_now.title = kl_theme_choose(KL_RGB(0x2e3a4c), KL_RGB(0xdde3ec));
	palette_now.icon = theme->icon;

	/* What is chosen or under the pointer, the line between two rows, and the news. */
	palette_now.accent = theme->accent;
	palette_now.selection = theme->selection;
	palette_now.selection_inactive = theme->selection_inactive;
	palette_now.hover = theme->hover;
	palette_now.separator = theme->row_separator;
	palette_now.good = theme->good;
	palette_now.bad = theme->bad;

	/* The controls, and the ink a pressed one is darkened (or lightened) with. */
	palette_now.control = theme->control;
	palette_now.control_edge = theme->control_edge;
	palette_now.field = kl_theme_follow(KL_RGB(0xffffff), KL_RGB(0x272c35));
	palette_now.track = theme->track;
	palette_now.rail = kl_theme_follow(KL_RGB(0xd3d9e2), KL_RGB(0x4b5361));
	palette_now.faded = kl_theme_follow(KL_RGB(0xeef1f5), KL_RGB(0x343b45));
	palette_now.pressed = kl_theme_choose(KL_RGB(0x1e2632), KL_RGB(0xffffff));

	/* The accent as text. */
	palette_now.accent_text = theme->accent_text;
}
