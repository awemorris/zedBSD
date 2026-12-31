/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The glide of the zoomed photo under a finger (pan.c).
 */

#ifndef PHOTOS_PAN_H
#define PHOTOS_PAN_H

#include "app.h"

/*
 * The scroller of the zoomed photo, one a window.  It holds how far the
 * area's left top corner is from the picture's, from the finger's press
 * until the picture rests (moving); held says the finger is on it.  The view
 * as the last step left it (and the size it was made for) tells a change
 * made another way, which ends the glide.
 */
struct ph_pan {
	struct kl_scroller *scroller;
	int held;
	int moving;
	double written_middle_x;
	double written_middle_y;
	double written_zoom;
	double written_fit_width;
	double written_fit_height;
	double written_area_width;
	double written_area_height;
	long written_open;
};

/* Makes the scroller: 0, or ENOMEM (the photo then does not move under a finger). */
int ph_pan_open(struct ph_pan *pan);
void ph_pan_close(struct ph_pan *pan);

/* A finger touches the picture's area: 1 when it caught a glide. */
int ph_pan_press(struct ph_pan *pan, struct ph_view *view, uint64_t now_us);

/* The finger has moved by dx, dy since it touched (logical units). */
void ph_pan_drag(struct ph_pan *pan, double dx, double dy);

/* The finger lifts at a speed (logical units a second), or the compositor takes it away. */
void ph_pan_release(struct ph_pan *pan, uint64_t now_us, double vx, double vy);
void ph_pan_cancel(struct ph_pan *pan, uint64_t now_us);

/* Moves the view on to a time: 1 while the picture moves by itself. */
int ph_pan_step(struct ph_pan *pan, struct ph_view *view, uint64_t now_us);

/* Ends a glide and the pull where they are. */
void ph_pan_stop(struct ph_pan *pan, struct ph_view *view);

#endif
