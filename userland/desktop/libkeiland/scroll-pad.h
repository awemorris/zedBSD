/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A touch pad's momentum (scroll-pad.c), for the scroller (scroll.c): the way
 * content goes on by itself after the fingers lift, as a function of the time
 * alone.  The ways and speeds here are logical pixels; the scroller turns
 * them into its positions.
 */

#ifndef LIBKEILAND_SCROLL_PAD_H
#define LIBKEILAND_SCROLL_PAD_H

/*
 * A touch pad's momentum: one flight of it, kept by an axis of a scroller while
 * it flies: the finger's speed it was thrown with and has now (mm/s), the way
 * gone (px), the last step's way, and the steps taken.
 */
struct pad_flight {
	double thrown;
	double finger;
	double way;
	double last;
	unsigned steps;
};

void pad_flight_start(struct pad_flight *flight, double speed);
int pad_flight_at(struct pad_flight *flight, double seconds, double *way, double *speed);
double pad_flight_when(const struct pad_flight *flight, double way);

#endif
