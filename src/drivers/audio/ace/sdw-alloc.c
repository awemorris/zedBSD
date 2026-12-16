/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SoundWire bandwidth assignment of the Intel ACE audio driver.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/kcrt.h>
#include <uapi/errno.h>

#include "sdw-alloc.h"

/*
 * The one frame the driver supports: 50 rows of 8 columns at 48 kHz, so a
 * frame holds 400 bit slots and a sample of one port arrives once a frame.
 */
#define SDW_ALLOC_ROWS			50U
#define SDW_ALLOC_COLUMNS		8U
#define SDW_ALLOC_FRAME_RATE_HZ		48000U

/*
 * The two streams: a pair of 16-bit channels each.
 *
 * Playback uses the manager's port 2, capture the manager's port 3 and the
 * peripheral's port 1; the manager's port number is the number of the data
 * interface that carries the stream.  The first bit slot of the first port
 * is slot 1.
 */
#define SDW_ALLOC_CHANNELS		2U
#define SDW_ALLOC_BITS			16U
#define SDW_ALLOC_PLAY_MANAGER_PORT	2U
#define SDW_ALLOC_CAPTURE_MANAGER_PORT	3U
#define SDW_ALLOC_CAPTURE_PERIPHERAL_PORT 1U
#define SDW_ALLOC_FIRST_OFFSET		1U

/*
 * The peripheral data ports that can carry playback.
 */
#define SDW_ALLOC_SPEAKER_PORT_LOW	5U
#define SDW_ALLOC_SPEAKER_PORT_HIGH	6U

/*
 * The limits that keep the arithmetic of a layout in range.
 *
 * Data ports are numbered 1 to 14.  A frame has at most 16 columns (the
 * column fields of a port are four bits wide) and at most 256 rows; a port
 * has at most 8 channels of at most 32 bits.  The check looks at no more than
 * 16 ports at a time, and keeps one bit for each slot of the largest frame.
 */
#define SDW_ALLOC_PORT_MAX		14U
#define SDW_ALLOC_COLUMNS_MAX		16U
#define SDW_ALLOC_ROWS_MAX		256U
#define SDW_ALLOC_CHANNELS_MAX		8U
#define SDW_ALLOC_BITS_MAX		32U
#define SDW_ALLOC_PORTS_MAX		16U
#define SDW_ALLOC_CELLS_MAX		(SDW_ALLOC_ROWS_MAX * SDW_ALLOC_COLUMNS_MAX)

/* Forward declarations of the static functions. */
static int alloc_check_one(const struct sdw_bus_shape *shape, const struct sdw_dp_layout *layout);
static int alloc_mark_slots(const struct sdw_bus_shape *shape, const struct sdw_dp_layout *layout, uint8_t *slots);

/*
 * Builds the fixed layout of the playback and the recording stream.
 *
 * Procedure referenced: Linux 7.1 drivers/soundwire/generic_bandwidth_allocation.c
 * (sdw_compute_group_params, _sdw_compute_port_params,
 * sdw_compute_master_ports): the number of columns a block covers is the
 * payload of all the ports scaled to the frame, rounded up; the block ends at
 * the last column; and each port starts where the previous one ended, the
 * first at offset 1.  The values here are worked out for two ports of 2
 * channels of 16 bits in the 50 by 8 frame: a payload of 64 bits, a block of
 * 2 columns (6 and 7), and offsets 1 and 33.
 */
int
sdw_alloc_fixed(
	const struct sdw_bus_shape *shape,
	unsigned speaker_port,
	struct sdw_dp_layout *play,
	struct sdw_dp_layout *capture)
{
	struct sdw_dp_layout layouts[2];
	uint64_t interval;
	uint64_t payload;
	uint64_t width;
	unsigned hstop;
	unsigned hstart;
	int error;

	/* Refuses a missing argument. */
	if (shape == NULL || play == NULL || capture == NULL)
		return EINVAL;

	/* Refuses any frame but the one the driver supports. */
	if (shape->rows != SDW_ALLOC_ROWS)
		return ENOTSUP;
	if (shape->columns != SDW_ALLOC_COLUMNS)
		return ENOTSUP;
	if (shape->frame_rate_hz != SDW_ALLOC_FRAME_RATE_HZ)
		return ENOTSUP;

	/* Refuses a speaker port that is neither of the two the codec offers. */
	if (speaker_port != SDW_ALLOC_SPEAKER_PORT_LOW &&
	    speaker_port != SDW_ALLOC_SPEAKER_PORT_HIGH)
		return ENOTSUP;

	/*
	 * Works out how many columns the two streams need: the bits of both
	 * ports spread over the frame, in whole columns.
	 */
	interval = (uint64_t)shape->rows * shape->columns;
	payload = 2U * (uint64_t)SDW_ALLOC_CHANNELS * SDW_ALLOC_BITS;
	width = ((uint64_t)shape->columns * payload + interval - 1U) / interval;
	hstop = shape->columns - 1U;
	hstart = hstop - (unsigned)width + 1U;

	/* Fills the playback port. */
	kern_memset(&layouts[0], 0, sizeof(layouts[0]));
	layouts[0].manager_port = SDW_ALLOC_PLAY_MANAGER_PORT;
	layouts[0].peripheral_port = speaker_port;
	layouts[0].capture = 0;
	layouts[0].channels = SDW_ALLOC_CHANNELS;
	layouts[0].bits = SDW_ALLOC_BITS;
	layouts[0].hstart = hstart;
	layouts[0].hstop = hstop;
	layouts[0].offset = SDW_ALLOC_FIRST_OFFSET;
	layouts[0].sample_interval = (unsigned)interval;

	/* Fills the recording port after the bits of the playback port. */
	kern_memset(&layouts[1], 0, sizeof(layouts[1]));
	layouts[1].manager_port = SDW_ALLOC_CAPTURE_MANAGER_PORT;
	layouts[1].peripheral_port = SDW_ALLOC_CAPTURE_PERIPHERAL_PORT;
	layouts[1].capture = 1;
	layouts[1].channels = SDW_ALLOC_CHANNELS;
	layouts[1].bits = SDW_ALLOC_BITS;
	layouts[1].hstart = hstart;
	layouts[1].hstop = hstop;
	layouts[1].offset = SDW_ALLOC_FIRST_OFFSET + SDW_ALLOC_CHANNELS * SDW_ALLOC_BITS;
	layouts[1].sample_interval = (unsigned)interval;

	/* Proves the two layouts fit in the frame before handing them out. */
	error = sdw_alloc_check(shape, layouts, 2);
	if (error != 0)
		return error;

	/* Hands the two layouts to the caller. */
	*play = layouts[0];
	*capture = layouts[1];

	/* Succeeded: the playback and the recording layouts are filled. */
	return 0;
}

/*
 * Checks that a set of port layouts fits in the frame.
 *
 * The slots of a port's block are numbered from 1 in the order a row of the
 * block is read: the columns from hstart to hstop of the first row, then the
 * same columns of the second row.  A port's bits take the slots from its
 * offset on, and every bit has to land on a column from 1 to the last one
 * (column 0 carries the control word) and on a row of the frame.  Every slot
 * is looked at, so ports with different blocks are checked as well as ports
 * that share one.  Besides what the frame asks, the check refuses a frame of
 * more than 256 rows or 16 columns, more than 16 ports, a data port number
 * outside 1 to 14 or used by two layouts, and a sample of more than 8
 * channels or 32 bits, because the registers cannot hold them.
 */
int
sdw_alloc_check(
	const struct sdw_bus_shape *shape,
	const struct sdw_dp_layout *ports,
	unsigned count)
{
	uint8_t slots[SDW_ALLOC_CELLS_MAX / 8U];
	unsigned index;
	unsigned other;
	int error;

	/* Refuses a missing argument and a set larger than the check keeps. */
	if (shape == NULL || ports == NULL)
		return EINVAL;
	if (count > SDW_ALLOC_PORTS_MAX)
		return EINVAL;

	/* Refuses a frame outside the sizes the check keeps a bit for. */
	if (shape->rows == 0U || shape->rows > SDW_ALLOC_ROWS_MAX)
		return EINVAL;
	if (shape->columns == 0U || shape->columns > SDW_ALLOC_COLUMNS_MAX)
		return EINVAL;

	/* Starts with every slot of the frame free. */
	kern_memset(slots, 0, sizeof(slots));

	/* Checks each port on its own, then takes the slots it needs. */
	for (index = 0;
	     index < count;
	     index++) {
		error = alloc_check_one(shape, &ports[index]);
		if (error != 0)
			return error;

		/* Refuses a data port number that two layouts both use. */
		for (other = 0;
		     other < index;
		     other++) {
			if (ports[other].manager_port == ports[index].manager_port)
				return EINVAL;
			if (ports[other].peripheral_port == ports[index].peripheral_port)
				return EINVAL;
		}

		/* Takes the slots, which fails when another port has one. */
		error = alloc_mark_slots(shape, &ports[index], slots);
		if (error != 0)
			return error;
	}

	/* Succeeded: every port fits and no two ports share a slot. */
	return 0;
}

/*
 * Checks the fields of one layout that do not depend on the other ports.
 */
static int
alloc_check_one(
	const struct sdw_bus_shape *shape,
	const struct sdw_dp_layout *layout)
{
	uint64_t interval;
	uint64_t width;
	uint64_t block_slots;
	uint64_t payload;
	uint64_t end;

	/* Refuses data port numbers the peripheral does not have. */
	if (layout->manager_port < 1U || layout->manager_port > SDW_ALLOC_PORT_MAX)
		return EINVAL;
	if (layout->peripheral_port < 1U || layout->peripheral_port > SDW_ALLOC_PORT_MAX)
		return EINVAL;

	/* Refuses a sample that has no channel or that is wider than a word. */
	if (layout->channels < 1U || layout->channels > SDW_ALLOC_CHANNELS_MAX)
		return EINVAL;
	if (layout->bits < 1U || layout->bits > SDW_ALLOC_BITS_MAX)
		return EINVAL;

	/* Refuses a sample interval that is not one frame. */
	interval = (uint64_t)shape->rows * shape->columns;
	if ((uint64_t)layout->sample_interval != interval)
		return EINVAL;

	/* Refuses a block outside the data columns, column 0 being control. */
	if (layout->hstart < 1U)
		return EINVAL;
	if (layout->hstop > shape->columns - 1U)
		return EINVAL;
	if (layout->hstart > layout->hstop)
		return EINVAL;

	/* Refuses a port whose bits do not all fit in the slots of its block. */
	width = (uint64_t)layout->hstop - layout->hstart + 1U;
	block_slots = (uint64_t)shape->rows * width;
	payload = (uint64_t)layout->channels * layout->bits;
	if (layout->offset < 1U)
		return EINVAL;
	end = (uint64_t)layout->offset - 1U + payload;
	if (end > block_slots)
		return EINVAL;

	/* Succeeded: the layout is sound on its own. */
	return 0;
}

/*
 * Takes the frame slots that the bits of one layout occupy.
 *
 * Refuses a slot that another port took earlier.  The layout has passed
 * alloc_check_one, so every bit lands inside the frame.
 */
static int
alloc_mark_slots(
	const struct sdw_bus_shape *shape,
	const struct sdw_dp_layout *layout,
	uint8_t *slots)
{
	uint64_t width;
	uint64_t payload;
	uint64_t step;
	uint64_t position;
	uint64_t row;
	uint64_t column;
	uint64_t slot;
	uint8_t bit;

	/* The block is read row by row over the columns hstart to hstop. */
	width = (uint64_t)layout->hstop - layout->hstart + 1U;
	payload = (uint64_t)layout->channels * layout->bits;

	/* Takes the frame slot of each bit of the port. */
	for (step = 0;
	     step < payload;
	     step++) {
		position = (uint64_t)layout->offset - 1U + step;
		row = position / width;
		column = (uint64_t)layout->hstart + position % width;
		slot = row * shape->columns + column;
		bit = (uint8_t)(1U << (unsigned)(slot % 8U));

		/* Refuses a slot that another bit already took. */
		if ((slots[slot / 8U] & bit) != 0U)
			return EINVAL;

		/* Marks the slot as taken. */
		slots[slot / 8U] = (uint8_t)(slots[slot / 8U] | bit);
	}

	/* Succeeded: the slots are taken. */
	return 0;
}
