/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fixed assignment of SoundWire bandwidth to the two audio streams, and
 * the checks that prove the assignment is consistent.
 *
 * The module is pure: it reads no register and takes no lock.  It also owns
 * the two types that describe the bus frame and a data port's place in it,
 * because both the manager and the port layers use them.
 */

#ifndef SDW_ALLOC_H
#define SDW_ALLOC_H

#include <stdint.h>

/*
 * The shape of the bus frame.
 *
 * One instance stands for the frame the manager runs: rows, columns, clock
 * and frame rate.  It is built once from the link properties and passed by
 * pointer to the layers that need it; it is never modified after that.
 */
struct sdw_bus_shape {
	/* fields: begin */
	unsigned reserved;
	unsigned rows;
	unsigned columns;
	unsigned frame_rate_hz;
	unsigned mclk_hz;
	unsigned clock_hz;
	/* fields: end */
};

/*
 * The place of one data port in the frame.
 *
 * One instance stands for the stream's port on both sides of the link: the
 * manager's and the peripheral's port numbers, the direction, the channel
 * count, the sample width, the start and stop columns, and the block offset.
 */
struct sdw_dp_layout {
	/* fields: begin */
	unsigned reserved;

	/* The data port number on the manager side and on the peripheral side. */
	unsigned manager_port;
	unsigned peripheral_port;

	/* Nonzero when the data flows from the peripheral to the host. */
	int capture;

	/* The number of channels and the bits of one sample of one channel. */
	unsigned channels;
	unsigned bits;

	/*
	 * The first and the last column the port's block covers, and the place
	 * of the port's first bit inside the block, counted from 1 in the
	 * order a row of the block is read.
	 */
	unsigned hstart;
	unsigned hstop;
	unsigned offset;

	/* The number of bit slots between two samples, which is one frame. */
	unsigned sample_interval;
	/* fields: end */
};

/*
 * Builds the fixed layout of the playback and the recording stream.
 *
 * Input: shape is not NULL; speaker_port selects the peripheral's data port
 * that carries playback, 5 or 6; play and capture are not NULL.
 * Output: on success play and capture are filled and do not overlap, every
 * bit lies inside the usable columns, and the sample interval matches the
 * shape.
 * Precondition: shape is the 48 kHz shape the driver supports.
 * Errors: ENOTSUP when shape is not the supported shape or speaker_port is
 * not 5 or 6, EINVAL for a NULL argument.
 * Spec: MIPI SoundWire 1.2 data port transport parameters (the values are
 * computed by hand from the frame shape).
 * Untrusted input: not applicable.
 * Locks: none; the function is pure.
 */
int
sdw_alloc_fixed(
	const struct sdw_bus_shape *shape,
	unsigned speaker_port,
	struct sdw_dp_layout *play,
	struct sdw_dp_layout *capture);

/*
 * Checks that a set of port layouts fits in the frame.
 *
 * Input: shape is not NULL; ports is an array of count layouts.
 * Output: returns 0 when every bit lies inside the usable columns, no two
 * ports overlap and each sample interval equals the frame's.
 * Precondition: none.
 * Errors: EINVAL when a layout overlaps another, lies outside the usable
 * columns or has a wrong sample interval, or an argument is NULL.
 * Spec: MIPI SoundWire 1.2 data port transport parameters.
 * Untrusted input: layouts are arbitrary; arithmetic is done in 64 bits.
 * Locks: none; the function is pure.
 */
int
sdw_alloc_check(
	const struct sdw_bus_shape *shape,
	const struct sdw_dp_layout *ports,
	unsigned count);

#endif
