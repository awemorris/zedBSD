/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The picture of a popup of a context menu of the layer for a plain Wayland
 * compositor: a rounded panel with a soft shadow, and its rows with their
 * marks, labels, shortcuts and submenu arrows, in the theme's colours.  The
 * sizes and looks follow the menus of the Keiland compositor
 * (userland/desktop/wayland/menu-shell.c).
 */

#include "apps/libkeiland/linux/menu-popup.h"

#include "userland/desktop/libkeiland/ui/window-scale.h"
#include "userland/desktop/libwayland/viewporter-client-protocol.h"

#include <string.h>

/* The panel's corner radius, and its shadow's softness, drop and colour. */
#define PAINT_RADIUS		10.0f
#define PAINT_SHADOW_SOFTNESS	8.0f
#define PAINT_SHADOW_DROP	3
#define PAINT_SHADOW_ALPHA	80

/* A separator's inset from the sides, and the selection's inset and corner radius. */
#define PAINT_RULE_INSET	12
#define PAINT_SELECTION_INSET	5
#define PAINT_SELECTION_RADIUS	6.0f

/* The room right of a row's text, the room of a submenu's arrow, and the gap left of a shortcut. */
#define PAINT_RIGHT		14
#define PAINT_ARROW		16
#define PAINT_GAP		24

/* The longest shortcut text, "Ctrl+Alt+Shift+Super+Backspace" with room. */
#define PAINT_SHORTCUT		48

static struct keiui_shm_buffer *paint_buffer(struct menu_popup *popup, int width, int height);
static void paint_panel(struct kl_canvas *canvas, const struct kl_theme *theme, const struct menu_popup *popup);
static void paint_rows(struct kl_canvas *canvas, const struct kl_theme *theme, const struct menu_popup *popup);
static void paint_row(struct kl_canvas *canvas, const struct kl_theme *theme, const struct menu_popup *popup, const struct menu_item *item, int top);
static void paint_mark(struct kl_canvas *canvas, const struct menu_item *item, float middle, kl_color ink);

/*
 * Draws a configured popup that is to be drawn again and commits it; with both
 * buffers still the compositor's it stays to be drawn at the next update.
 */
void
keiui_menu_paint(
	struct menu_popup *popup)
{
	struct keiui_chrome *chrome;
	struct keiui_shm_buffer *buffer;
	struct kl_canvas canvas;
	const struct kl_theme *theme;
	unsigned scale;
	int width;
	int height;
	int pixels_across;
	int pixels_down;
	int error;

	/* Nothing to do, or no configure yet to draw for. */
	if (!popup->configured || !popup->dirty)
		return;

	/* The surface: the content and the shadow's room round it, at the screen's scale. */
	chrome = popup->menus->chrome;
	scale = keiui_chrome_scale(chrome, popup->viewport);
	width = popup->width + 2 * MENU_MARGIN;
	height = popup->height + 2 * MENU_MARGIN;
	pixels_across = (int)keiui_scale_pixels((uint32_t)width, scale);
	pixels_down = (int)keiui_scale_pixels((uint32_t)height, scale);
	buffer = paint_buffer(popup, pixels_across, pixels_down);
	if (buffer == NULL)
		return;

	/* A clear canvas, drawn in logical units. */
	memset(buffer->pixels, 0, buffer->size);
	error = kl_canvas_init(&canvas, buffer->pixels, (size_t)pixels_across, pixels_across, pixels_down);
	if (error != 0)
		return;
	kl_canvas_set_scale(&canvas, keiui_scale_96(scale));

	/* The panel, then its rows. */
	theme = kl_theme_default();
	paint_panel(&canvas, theme, popup);
	paint_rows(&canvas, theme, popup);
	kl_canvas_release(&canvas);

	/* Shown at the popup's logical size. */
	wl_surface_attach(popup->surface, buffer->buffer, 0, 0);
	if (popup->viewport != NULL)
		wp_viewport_set_destination(popup->viewport, width, height);
	wl_surface_damage_buffer(popup->surface, 0, 0, pixels_across, pixels_down);
	wl_surface_commit(popup->surface);
	buffer->busy = 1;
	popup->dirty = 0U;
	(void)wl_display_flush(chrome->window->display);
}

/* Finds a popup's buffer the compositor has given back, remade at the size when it differs; NULL when none is free or none can be made. */
static struct keiui_shm_buffer *
paint_buffer(
	struct menu_popup *popup,
	int width,
	int height)
{
	struct keiui_shm_buffer *buffer;
	int index;
	int error;

	/* The first free one. */
	for (index = 0; index < MENU_BUFFERS; index++) {
		buffer = &popup->buffers[index];
		if (buffer->busy)
			continue;

		/* Of the size already. */
		if (buffer->buffer != NULL && buffer->width == width && buffer->height == height)
			return buffer;

		/* Remade at the size. */
		keiui_shm_free(buffer);
		error = keiui_shm_make(popup->menus->chrome->window, buffer, width, height);
		if (error != 0)
			return NULL;

		/* Reports the new one. */
		return buffer;
	}

	/* Both are the compositor's still. */
	return NULL;
}

/* Draws the panel: its shadow, its ground and its edge. */
static void
paint_panel(
	struct kl_canvas *canvas,
	const struct kl_theme *theme,
	const struct menu_popup *popup)
{
	float left;
	float top;
	float width;
	float height;

	left = (float)MENU_MARGIN;
	top = (float)MENU_MARGIN;
	width = (float)popup->width;
	height = (float)popup->height;

	/* The shadow drops a little below the panel. */
	kl_canvas_shadow(canvas, left, top + (float)PAINT_SHADOW_DROP, width, height, PAINT_RADIUS, PAINT_SHADOW_SOFTNESS, KL_RGBA(0, PAINT_SHADOW_ALPHA));

	/* The panel's colour over the window's ground, which the panel alone would let show through. */
	kl_canvas_round(canvas, left, top, width, height, PAINT_RADIUS, theme->ground_top);
	kl_canvas_round(canvas, left, top, width, height, PAINT_RADIUS, theme->panel);
	kl_canvas_round_border(canvas, left, top, width, height, PAINT_RADIUS, 1.0f, theme->control_edge);
}

/* Draws the rows, cut at the spaces above and below, as the scroll puts them. */
static void
paint_rows(
	struct kl_canvas *canvas,
	const struct kl_theme *theme,
	const struct menu_popup *popup)
{
	const struct kl_menu *menu;
	const struct menu_item *item;
	struct kl_rect clip;
	int row_height;
	int top;

	/* The part of the panel the rows show in. */
	clip.x = MENU_MARGIN;
	clip.y = MENU_MARGIN + MENU_PAD;
	clip.width = popup->width;
	clip.height = popup->height - 2 * MENU_PAD;
	kl_canvas_clip_push(canvas, &clip);

	/* Each row under the one above. */
	menu = popup->menus->menu;
	top = MENU_MARGIN + MENU_PAD - popup->scroll;
	for (item = keiui_menu_next(menu, popup->parent, NULL);
	     item != NULL;
	     item = keiui_menu_next(menu, popup->parent, item)) {
		paint_row(canvas, theme, popup, item, top);
		row_height = keiui_menu_row_height(item);
		top += row_height;
	}

	kl_canvas_clip_pop(canvas);
}

/* Draws one row: a separator's line, or the selection, the mark, the shortcut, the arrow and the label. */
static void
paint_row(
	struct kl_canvas *canvas,
	const struct kl_theme *theme,
	const struct menu_popup *popup,
	const struct menu_item *item,
	int top)
{
	struct kl_text *text;
	struct kl_rect rule;
	char shortcut[PAINT_SHORTCUT];
	kl_color ink;
	kl_color hint;
	float middle;
	float arrow;
	size_t length;
	int baseline;
	int right;
	int hint_width;

	/* A separator is a line between the sides. */
	if (item->type == KL_MENU_ITEM_SEPARATOR) {
		rule.x = MENU_MARGIN + PAINT_RULE_INSET;
		rule.y = top + MENU_RULE / 2;
		rule.width = popup->width - 2 * PAINT_RULE_INSET;
		rule.height = 1;
		kl_canvas_fill(canvas, &rule, theme->separator);
		return;
	}

	/* The selected row's ground, and the inks on it; a disabled row is faint. */
	ink = theme->text;
	hint = theme->text_secondary;
	if (item->id == popup->selected) {
		kl_canvas_round(canvas, (float)(MENU_MARGIN + PAINT_SELECTION_INSET), (float)top + 1.0f, (float)(popup->width - 2 * PAINT_SELECTION_INSET),
				(float)(MENU_ROW - 2), PAINT_SELECTION_RADIUS, theme->accent);
		ink = theme->accent_ink;
		hint = theme->accent_ink;
	}
	if (!item->enabled) {
		ink = theme->text_faint;
		hint = theme->text_faint;
	}

	/* The check or radio mark left of the label. */
	middle = (float)top + (float)MENU_ROW / 2.0f;
	paint_mark(canvas, item, middle, ink);

	/* A submenu's arrow at the right, with its room. */
	right = MENU_MARGIN + popup->width - PAINT_RIGHT;
	if (item->type == KL_MENU_ITEM_SUBMENU) {
		arrow = (float)right;
		kl_canvas_line(canvas, arrow - 5.0f, middle - 4.0f, arrow - 1.0f, middle, 1.5f, hint);
		kl_canvas_line(canvas, arrow - 1.0f, middle, arrow - 5.0f, middle + 4.0f, 1.5f, hint);
		right -= PAINT_ARROW;
	}

	/* The shortcut against the right end. */
	text = &popup->menus->chrome->text;
	baseline = kl_text_center(MENU_TEXT_SIZE, top, MENU_ROW);
	keiui_menu_shortcut_text(item, shortcut, sizeof(shortcut));
	if (shortcut[0] != '\0') {
		length = strlen(shortcut);
		hint_width = kl_text_width(text, shortcut, length, MENU_TEXT_SIZE, 0);
		(void)kl_text_draw(text, canvas, right - hint_width, baseline, shortcut, length, MENU_TEXT_SIZE, 0, hint);
		right -= hint_width + PAINT_GAP;
	}

	/* The label, cut with an ellipsis where it does not fit. */
	(void)kl_text_draw_fit(text, canvas, MENU_MARGIN + MENU_GUTTER, baseline, item->label, MENU_TEXT_SIZE, 0, right - MENU_MARGIN - MENU_GUTTER, ink);
}

/* Draws a checked checkbox's tick or a checked radio item's dot in the gutter. */
static void
paint_mark(
	struct kl_canvas *canvas,
	const struct menu_item *item,
	float middle,
	kl_color ink)
{
	float left;

	/* Only a checked item has a mark. */
	if (!item->checked)
		return;
	left = (float)MENU_MARGIN;

	/* A tick, or a dot. */
	if (item->type == KL_MENU_ITEM_CHECKBOX) {
		kl_canvas_line(canvas, left + 12.0f, middle, left + 15.5f, middle + 4.0f, 1.8f, ink);
		kl_canvas_line(canvas, left + 15.5f, middle + 4.0f, left + 21.5f, middle - 4.5f, 1.8f, ink);
	} else if (item->type == KL_MENU_ITEM_RADIO) {
		kl_canvas_circle(canvas, left + 17.0f, middle, 4.0f, ink);
	}
}
