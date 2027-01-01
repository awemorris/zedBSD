/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The touch of PDF Viewer's sidebar: the column of thumbnails or the table of
 * contents follows one finger, or a touch pad's two, and let go fast glides on
 * and slows down, past either end stretching and springing back, with a
 * scroller of its own apart from the pages'.  A finger that touches a gliding
 * column stops it and chooses nothing; one that lifts without moving clicks
 * what it is over, as the pointer does.  A second finger and a long press do
 * nothing there.
 */

#ifndef PDFVIEWER_TOUCH_SIDEBAR_H
#define PDFVIEWER_TOUCH_SIDEBAR_H

#include "viewer.h"

#include <keiland/keiland.h>

/*
 * The finger on the sidebar and what the column does: the gestures of that
 * finger, the scroller that moves the column, and the state between them.
 *
 * fingers is 1 while a finger (id) is held by the sidebar.  pressed says the
 * scroller holds a touch not let go, dragging that the finger drags, moving
 * that the scroller owns the column (from a touch until it rests), and caught
 * that the touch caught the gliding column (it chooses nothing).  contents
 * and document are the column the scroller took (the table of contents or the
 * thumbnails, and of which document: its worker, only compared and never
 * followed), written the place it last set, so that a move made elsewhere
 * (the wheel, the page in view followed, a resize, a switch) is seen and
 * taken over.  largest and height are the scroller's
 * bounds as last set, and base the drag's offset when it was last pressed.
 */
struct pv_sidebar_touch {
	struct kl_gesture *gesture;
	struct kl_scroller *scroller;
	unsigned fingers;
	int32_t id;
	int pressed;
	int dragging;
	int moving;
	int caught;
	int contents;
	const struct pv_worker *document;
	double written;
	double largest;
	double height;
	double base;
};

/* The sidebar's touch (touch-sidebar.c). */
int pv_sidebar_touch_open(struct pv_sidebar_touch *side);
void pv_sidebar_touch_close(struct pv_sidebar_touch *side);
void pv_sidebar_touch_event(struct pv_sidebar_touch *side, struct pv_app *app, const struct kl_window_event *event);
void pv_sidebar_touch_pad(struct pv_sidebar_touch *side, struct pv_app *app, const struct kl_window_event *event);
void pv_sidebar_touch_pad_stop(struct pv_sidebar_touch *side, const struct kl_window_event *event);
int pv_sidebar_touch_tick(struct pv_sidebar_touch *side, struct pv_app *app, uint64_t now);

#endif
