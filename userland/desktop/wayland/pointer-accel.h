/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A mouse's pointer acceleration (pointer-accel.c): turns a
 * relative motion in the mouse's counts into units of the plane at the
 * user's speed (a percentage) and a gain that grows with how fast the
 * mouse moves: whole units, or 256ths of a unit on an output at another
 * scale than 100 %, where a unit is more than a pixel.
 *
 * It knows nothing of the seat: the caller hands it each report's motion
 * with the report's time and moves the pointer by what it gives back
 * (input.c).  So the host tests run it alone.
 *
 * The gain of a touch pad's two-finger scroll, which grows with the
 * fingers' speed, is here too (touchpad.c asks it).
 */

#ifndef KWL_POINTER_ACCEL_H
#define KWL_POINTER_ACCEL_H

#include <stdint.h>

/* The acceleration's levels, as the settings mouse.acceleration and touchpad.acceleration hold them. */
#define KWL_ACCEL_NONE		0
#define KWL_ACCEL_MILD		1
#define KWL_ACCEL_MEDIUM	2
#define KWL_ACCEL_STRONG	3

/*
 * One mouse's acceleration: the fractions of a pixel the last reports left
 * over (in 1/25600 of a pixel: hundredths of the speed times 1/256 of the
 * gain), and the time of the last report that moved (started is zero
 * before the first).
 */
struct kwl_pointer_accel {
	int64_t remainder_x;
	int64_t remainder_y;
	uint64_t last_us;
	unsigned started;
};

void kwl_pointer_accel_init(struct kwl_pointer_accel *accel);
int64_t kwl_pointer_accel_gain(int64_t counts_per_second, int32_t level);
void kwl_pointer_accel_move(struct kwl_pointer_accel *accel, int64_t dx, int64_t dy, uint64_t time_us, int32_t speed, int32_t level, int64_t *pixels_x, int64_t *pixels_y);
void kwl_pointer_accel_move_fine(struct kwl_pointer_accel *accel, int64_t dx, int64_t dy, uint64_t time_us, int32_t speed, int32_t level, int64_t *fine_x, int64_t *fine_y);
double kwl_scroll_gain(double speed);

#endif
