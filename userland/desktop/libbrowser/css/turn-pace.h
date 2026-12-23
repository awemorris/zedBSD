/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How often the animations whose values only turn (spinners) take a step.
 *
 * A step costs the page an update (its styles, its layout and its painting),
 * so the time between two steps follows what the last few updates took: a
 * fast machine turns them at every frame or every second one, a slow one
 * keeps the longest time, at which a spinner leaves the machine to the page.
 * The table of the motions (motion.c) owns one pace for all that turn; it is
 * used on the page's thread.  Times are in seconds.
 */

#ifndef KEILAND_BROWSER_CSS_TURN_PACE_H
#define KEILAND_BROWSER_CSS_TURN_PACE_H

/* How many updates the pace is judged by: the middle one of an odd number, so that two that stand out change nothing. */
#define CSS_TURN_COSTS 5

/*
 * The pace of the animations that turn: which of the times between steps
 * they take now (level, the shortest first), and what the updates since the
 * level changed took (a ring: count kept, the next one goes to place).
 *
 * After the updates of the steps alone slowed the pace (slowed), it is not
 * made quicker for hold seconds from slowed_at.  The updates that had other
 * work in them (shared) only tell the most a step may have cost: heavy is
 * set while nothing but dear ones came since heavy_since, the last of them at
 * shared_at.  late tells that the step taken last came a frame or more after
 * its time, as when the drawing does not keep up.
 *
 * over is set while the middle one of the updates of the steps alone takes
 * too much of the time between steps, since over_since.
 *
 * stepped_at is the time of the step taken last, and frame how long a frame of
 * the display is, as far as the steps of every frame have shown (that of 60 Hz
 * at most); steps counts the first of them, which tell nothing.
 */
struct css_turn_pace {
	int level;
	double costs[CSS_TURN_COSTS];
	int count;
	int place;
	int slowed;
	double slowed_at;
	double hold;
	int heavy;
	double heavy_since;
	double shared_at;
	int late;
	int over;
	double over_since;
	int steps;
	double stepped_at;
	double frame;
};

void css_turn_pace_start(struct css_turn_pace *pace);
void css_turn_pace_note(struct css_turn_pace *pace, double now, double cost, int alone);
double css_turn_pace_next(struct css_turn_pace *pace, double due, double now, int sure);
int css_turn_pace_due(double due, double now);
int css_turn_pace_every_frame(const struct css_turn_pace *pace);

#endif
