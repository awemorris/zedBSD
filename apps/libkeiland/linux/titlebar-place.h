/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where the controls of the title bar go that the layer for a plain Wayland
 * compositor draws: the navigation and the reload at the left, the box
 * (a breadcrumb or a search) after them, and every other control at the
 * right, before the window's buttons.  The placing draws nothing and asks
 * nothing of Wayland, so it is the same for the same input.  The places are
 * in the bar's logical units.
 */

#ifndef KEIUI_TITLEBAR_PLACE_H
#define KEIUI_TITLEBAR_PLACE_H

#include <keiland/keiland_canvas.h>
#include <keiland/keiland_titlebar.h>

/* The bar's height, the room at each of its ends, and the room between two of its parts. */
#define KEIUI_TITLEBAR_HEIGHT		40
#define KEIUI_TITLEBAR_EDGE		8
#define KEIUI_TITLEBAR_GAP		4

/* A square control's side (the box is as high), and the room a button's label has at its two sides together. */
#define KEIUI_TITLEBAR_SIDE		30
#define KEIUI_TITLEBAR_LABEL_PADDING	24

/* The box's least and most width, and the least bare bar left after it to drag the window by. */
#define KEIUI_TITLEBAR_BOX_LEAST	120
#define KEIUI_TITLEBAR_BOX_MOST		800
#define KEIUI_TITLEBAR_DRAG_ROOM	48

/* The part of the bar a control goes to. */
#define KEIUI_TITLEBAR_LEFT		0U
#define KEIUI_TITLEBAR_BOX		1U
#define KEIUI_TITLEBAR_RIGHT		2U

/*
 * One control as the placing sees it: its role, priority and the width of
 * its label (only a control drawn as a button with a label needs one), and
 * what the placing gives back, the part it went to, its place and whether
 * the bar has room to show it.
 */
struct keiui_titlebar_item {
	unsigned role;
	unsigned priority;
	int label_width;
	unsigned side;
	struct kl_rect place;
	int shown;
};

/* Reports whether a role is drawn as a picture alone (titlebar-place.c). */
int keiui_titlebar_is_picture(unsigned role);

/* Places the controls, in their order, on a bar of a width whose window buttons take buttons_width at its right end (0 for none) (titlebar-place.c). */
void keiui_titlebar_place(struct keiui_titlebar_item *items, unsigned count, int width, int buttons_width);

#endif
