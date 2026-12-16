/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the SoundWire bandwidth assignment.
 *
 * Every expected value is worked out by hand from the frame.  The frame is 50
 * rows of 8 columns, so it holds 400 bit slots and one sample of a port
 * arrives every 400 slots.  Column 0 carries the control word, so the data
 * columns are 1 to 7.  Two ports of 2 channels of 16 bits carry 64 bits; at 8
 * columns over a 400-slot frame that is 8 * 64 / 400 = 1.28 columns, which
 * rounds up to 2, so the block is columns 6 and 7.  A block of 2 columns has
 * 50 * 2 = 100 slots, numbered from 1.  The first port takes slots 1 to 32
 * (offset 1) and the second takes slots 33 to 64 (offset 33).  Slot s of a
 * block of width w starting at column c is in row (s - 1) / w and column
 * c + (s - 1) % w.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ace-internal.h"
#include "check.h"
#include "fake-kern.h"

/* A value that no function writes, to show an output is untouched. */
#define SENTINEL	0xA5U

static struct sdw_bus_shape shape;

static void
shape_init(void)
{
	memset(&shape, 0, sizeof(shape));
	shape.rows = 50;
	shape.columns = 8;
	shape.frame_rate_hz = 48000;
	shape.mclk_hz = 19200000;
	shape.clock_hz = 19200000;
}

/*
 * The two layouts of the table, filled by hand.
 */
static void
table_layouts(struct sdw_dp_layout *play, struct sdw_dp_layout *capture, unsigned speaker)
{
	memset(play, 0, sizeof(*play));
	play->manager_port = 2;
	play->peripheral_port = speaker;
	play->capture = 0;
	play->channels = 2;
	play->bits = 16;
	play->hstart = 6;
	play->hstop = 7;
	play->offset = 1;
	play->sample_interval = 400;

	memset(capture, 0, sizeof(*capture));
	capture->manager_port = 3;
	capture->peripheral_port = 1;
	capture->capture = 1;
	capture->channels = 2;
	capture->bits = 16;
	capture->hstart = 6;
	capture->hstop = 7;
	capture->offset = 33;
	capture->sample_interval = 400;
}

static void
check_layout_equal(const struct sdw_dp_layout *got, const struct sdw_dp_layout *want)
{
	CHECK_EQ_U32(got->manager_port, want->manager_port);
	CHECK_EQ_U32(got->peripheral_port, want->peripheral_port);
	CHECK_EQ_INT(got->capture != 0, want->capture != 0);
	CHECK_EQ_U32(got->channels, want->channels);
	CHECK_EQ_U32(got->bits, want->bits);
	CHECK_EQ_U32(got->hstart, want->hstart);
	CHECK_EQ_U32(got->hstop, want->hstop);
	CHECK_EQ_U32(got->offset, want->offset);
	CHECK_EQ_U32(got->sample_interval, want->sample_interval);
}

/*
 * The fixed layouts are the table: the headphone port 5 or the speaker port
 * 6 for playback, the microphone port 1 for recording.
 */
static void
test_fixed(void)
{
	struct sdw_dp_layout play;
	struct sdw_dp_layout capture;
	struct sdw_dp_layout want_play;
	struct sdw_dp_layout want_capture;

	shape_init();

	table_layouts(&want_play, &want_capture, 5);
	CHECK_EQ_INT(sdw_alloc_fixed(&shape, 5, &play, &capture), 0);
	check_layout_equal(&play, &want_play);
	check_layout_equal(&capture, &want_capture);

	table_layouts(&want_play, &want_capture, 6);
	CHECK_EQ_INT(sdw_alloc_fixed(&shape, 6, &play, &capture), 0);
	check_layout_equal(&play, &want_play);
	check_layout_equal(&capture, &want_capture);

	/* What the function builds passes the check. */
	{
		struct sdw_dp_layout both[2];

		both[0] = play;
		both[1] = capture;
		CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), 0);
	}
}

static void
test_fixed_errors(void)
{
	struct sdw_dp_layout play;
	struct sdw_dp_layout capture;
	struct sdw_bus_shape bad;

	shape_init();

	/* A missing argument is invalid. */
	CHECK_EQ_INT(sdw_alloc_fixed(NULL, 5, &play, &capture), EINVAL);
	CHECK_EQ_INT(sdw_alloc_fixed(&shape, 5, NULL, &capture), EINVAL);
	CHECK_EQ_INT(sdw_alloc_fixed(&shape, 5, &play, NULL), EINVAL);

	/* A speaker port that is neither 5 nor 6 is out of scope, and nothing is written. */
	memset(&play, SENTINEL, sizeof(play));
	memset(&capture, SENTINEL, sizeof(capture));
	CHECK_EQ_INT(sdw_alloc_fixed(&shape, 4, &play, &capture), ENOTSUP);
	CHECK_EQ_INT(sdw_alloc_fixed(&shape, 7, &play, &capture), ENOTSUP);
	CHECK_EQ_INT(sdw_alloc_fixed(&shape, 0, &play, &capture), ENOTSUP);
	CHECK_EQ_U32(play.manager_port, 0xA5A5A5A5U);
	CHECK_EQ_U32(capture.offset, 0xA5A5A5A5U);

	/* A frame that is not the 50 by 8 at 48 kHz is out of scope. */
	bad = shape;
	bad.rows = 49;
	CHECK_EQ_INT(sdw_alloc_fixed(&bad, 5, &play, &capture), ENOTSUP);
	bad = shape;
	bad.columns = 16;
	CHECK_EQ_INT(sdw_alloc_fixed(&bad, 5, &play, &capture), ENOTSUP);
	bad = shape;
	bad.frame_rate_hz = 44100;
	CHECK_EQ_INT(sdw_alloc_fixed(&bad, 5, &play, &capture), ENOTSUP);
	CHECK_EQ_U32(play.manager_port, 0xA5A5A5A5U);
}

/*
 * Each broken invariant of the table is refused.
 */
static void
test_check_invariants(void)
{
	struct sdw_dp_layout both[2];
	struct sdw_bus_shape other;

	shape_init();

	/* The table itself fits. */
	table_layouts(&both[0], &both[1], 5);
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), 0);

	/* Slot 32 belongs to both ports when the second starts at offset 32. */
	table_layouts(&both[0], &both[1], 5);
	both[1].offset = 32;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);

	/* A gap between the ports does no harm: offset 34 takes slots 34 to 65. */
	table_layouts(&both[0], &both[1], 5);
	both[1].offset = 34;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), 0);

	/* The block has 100 slots: offset 69 ends at slot 100, offset 70 at 101. */
	table_layouts(&both[0], &both[1], 5);
	both[1].offset = 69;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), 0);
	both[1].offset = 70;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);

	/* Offset 0 is not a slot. */
	table_layouts(&both[0], &both[1], 5);
	both[1].offset = 0;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);

	/* Column 0 is the control word, and 8 is past the last column of 8. */
	table_layouts(&both[0], &both[1], 5);
	both[0].hstart = 0;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
	table_layouts(&both[0], &both[1], 5);
	both[0].hstop = 8;
	both[1].hstop = 8;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);

	/* A block whose first column is after its last is empty. */
	table_layouts(&both[0], &both[1], 5);
	both[0].hstart = 7;
	both[0].hstop = 6;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);

	/* The sample interval is one frame, 400 slots. */
	table_layouts(&both[0], &both[1], 5);
	both[0].sample_interval = 399;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
	table_layouts(&both[0], &both[1], 5);
	both[1].sample_interval = 401;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);

	/* The frame the interval is taken from is the one given: 50 by 16 is 800. */
	other = shape;
	other.columns = 16;
	table_layouts(&both[0], &both[1], 5);
	both[0].sample_interval = 800;
	both[1].sample_interval = 800;
	both[0].hstart = 14;
	both[0].hstop = 15;
	both[1].hstart = 14;
	both[1].hstop = 15;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 2), 0);

	/* A data port number can carry one stream. */
	table_layouts(&both[0], &both[1], 5);
	both[1].manager_port = 2;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
	table_layouts(&both[0], &both[1], 1);
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);

	/* A sample needs at least one channel and at most 8, and 1 to 32 bits. */
	table_layouts(&both[0], &both[1], 5);
	both[0].channels = 0;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
	table_layouts(&both[0], &both[1], 5);
	both[0].channels = 9;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
	table_layouts(&both[0], &both[1], 5);
	both[0].bits = 0;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
	table_layouts(&both[0], &both[1], 5);
	both[0].bits = 33;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);

	/* The data ports are numbered 1 to 14. */
	table_layouts(&both[0], &both[1], 5);
	both[0].manager_port = 0;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
	table_layouts(&both[0], &both[1], 5);
	both[0].peripheral_port = 15;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
}

/*
 * Ports with different blocks are checked slot by slot.
 */
static void
test_check_blocks(void)
{
	struct sdw_dp_layout both[2];

	shape_init();

	/*
	 * The first port takes columns 6 and 7 of rows 0 to 15.  A second port
	 * in columns 4 and 5 at offset 1 takes columns 4 and 5 of the same rows:
	 * no slot is shared.
	 */
	table_layouts(&both[0], &both[1], 5);
	both[1].hstart = 4;
	both[1].hstop = 5;
	both[1].offset = 1;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), 0);

	/*
	 * In columns 5 and 6 the second port's second column is column 6 of the
	 * same rows, which the first port has.
	 */
	table_layouts(&both[0], &both[1], 5);
	both[1].hstart = 5;
	both[1].hstop = 6;
	both[1].offset = 1;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);

	/*
	 * A block of one column, column 7, has 50 slots.  A port of 32 bits at
	 * offset 19 ends at slot 50, at offset 20 at slot 51.  Columns 6 and 7
	 * of the first port use column 7 in rows 0 to 15 only, so the second
	 * port (rows 18 to 49 of column 7) is clear of them.
	 */
	table_layouts(&both[0], &both[1], 5);
	both[1].hstart = 7;
	both[1].hstop = 7;
	both[1].offset = 19;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), 0);
	both[1].offset = 20;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);

	/* Offset 17 reaches row 16 to row 47, which is clear; offset 1 reaches row 0. */
	table_layouts(&both[0], &both[1], 5);
	both[1].hstart = 7;
	both[1].hstop = 7;
	both[1].offset = 17;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), 0);
	both[1].offset = 16;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
}

/*
 * Arguments that are missing or huge are refused without overflow.
 */
static void
test_check_arguments(void)
{
	struct sdw_dp_layout both[2];
	struct sdw_dp_layout many[17];
	struct sdw_bus_shape other;
	unsigned index;

	shape_init();
	table_layouts(&both[0], &both[1], 5);

	CHECK_EQ_INT(sdw_alloc_check(NULL, both, 2), EINVAL);
	CHECK_EQ_INT(sdw_alloc_check(&shape, NULL, 2), EINVAL);

	/* No layout is a set that fits. */
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 0), 0);

	/* A single layout, and the first of the table on its own. */
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 1), 0);

	/* More layouts than the check keeps are refused. */
	for (index = 0; index < 17; index++) {
		many[index] = both[0];
		many[index].manager_port = 1 + index % 14;
		many[index].peripheral_port = 1 + index % 14;
	}
	CHECK_EQ_INT(sdw_alloc_check(&shape, many, 17), EINVAL);

	/* A frame of no row, no column, too many rows or too many columns is refused. */
	other = shape;
	other.rows = 0;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 2), EINVAL);
	other = shape;
	other.columns = 0;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 2), EINVAL);
	other = shape;
	other.rows = 257;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 2), EINVAL);
	other = shape;
	other.columns = 17;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 2), EINVAL);

	/* Fields at the top of their range do not wrap round. */
	table_layouts(&both[0], &both[1], 5);
	both[0].offset = 0xFFFFFFFFU;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
	table_layouts(&both[0], &both[1], 5);
	both[0].hstop = 0xFFFFFFFFU;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
	table_layouts(&both[0], &both[1], 5);
	both[0].hstart = 0xFFFFFFFFU;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
	table_layouts(&both[0], &both[1], 5);
	both[0].sample_interval = 0xFFFFFFFFU;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
	table_layouts(&both[0], &both[1], 5);
	both[0].channels = 0xFFFFFFFFU;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
	table_layouts(&both[0], &both[1], 5);
	both[0].bits = 0xFFFFFFFFU;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
}

/*
 * The limits are exact: the value at the limit is accepted and the next one
 * is refused, and each refusal is for that one limit alone.
 */
static void
test_check_limits(void)
{
	struct sdw_dp_layout both[2];
	struct sdw_dp_layout *heap;
	struct sdw_bus_shape other;

	shape_init();

	/*
	 * Columns 1 to 7 of the 50 rows give 350 slots, so 8 channels of 32
	 * bits (256 slots) and 9 channels of 16 bits (144 slots) both fit in
	 * the block; only the limit of 8 channels and of 32 bits refuses.
	 */
	table_layouts(&both[0], &both[1], 5);
	both[0].hstart = 1;
	both[0].hstop = 7;
	both[0].channels = 8;
	both[0].bits = 16;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 1), 0);
	both[0].channels = 9;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 1), EINVAL);
	both[0].channels = 1;
	both[0].bits = 32;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 1), 0);
	both[0].bits = 33;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 1), EINVAL);
	both[0].channels = 8;
	both[0].bits = 32;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 1), 0);
	both[0].channels = 1;
	both[0].bits = 1;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 1), 0);

	/* The data port numbers 1 and 14 are the ends of the range, on either side. */
	table_layouts(&both[0], &both[1], 5);
	both[0].manager_port = 14;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), 0);
	both[0].manager_port = 15;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
	both[0].manager_port = 0;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
	both[0].manager_port = 1;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), 0);
	table_layouts(&both[0], &both[1], 14);
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), 0);
	table_layouts(&both[0], &both[1], 15);
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
	table_layouts(&both[0], &both[1], 0);
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
	table_layouts(&both[0], &both[1], 5);
	both[1].peripheral_port = 0;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);
	table_layouts(&both[0], &both[1], 5);
	both[1].manager_port = 15;
	CHECK_EQ_INT(sdw_alloc_check(&shape, both, 2), EINVAL);

	/*
	 * A set of more than 16 layouts is refused before any of it is read:
	 * the array holds two and the count says 17, 16 and 1000.  (No 15
	 * layouts can be told apart from 16 or 17 by an answer, since a
	 * 15th layout has to repeat one of the 14 port numbers.)
	 */
	heap = malloc(2U * sizeof(*heap));
	CHECK(heap != NULL);
	if (heap != NULL) {
		table_layouts(&heap[0], &heap[1], 5);
		CHECK_EQ_INT(sdw_alloc_check(&shape, heap, 17), EINVAL);
		CHECK_EQ_INT(sdw_alloc_check(&shape, heap, 1000), EINVAL);
		CHECK_EQ_INT(sdw_alloc_check(&shape, heap, 0xFFFFFFFFU), EINVAL);
		CHECK_EQ_INT(sdw_alloc_check(&shape, heap, 2), 0);
		free(heap);
	}

	/* A frame of 0 rows or 0 columns holds nothing, even with no layout to check. */
	other = shape;
	other.rows = 0;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 0), EINVAL);
	other = shape;
	other.columns = 0;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 0), EINVAL);
	other = shape;
	other.rows = 0;
	other.columns = 0;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 0), EINVAL);

	/* A frame of 1 row and 1 column is a frame (and is all control). */
	other = shape;
	other.rows = 1;
	other.columns = 1;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 0), 0);

	/* The most rows and columns, 256 and 16, are allowed; one more of either is not. */
	other = shape;
	other.rows = 256;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 0), 0);
	other.rows = 257;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 0), EINVAL);
	other = shape;
	other.columns = 16;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 0), 0);
	other.columns = 17;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 0), EINVAL);

	/*
	 * The same with a layout that is right for the frame: 257 rows of 8
	 * columns is an interval of 2056, and 50 rows of 17 columns is 850.
	 */
	table_layouts(&both[0], &both[1], 5);
	other = shape;
	other.rows = 256;
	both[0].sample_interval = 2048;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 1), 0);
	other.rows = 257;
	both[0].sample_interval = 2056;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 1), EINVAL);
	table_layouts(&both[0], &both[1], 5);
	other = shape;
	other.columns = 17;
	both[0].sample_interval = 850;
	both[0].hstart = 15;
	both[0].hstop = 16;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 1), EINVAL);
	other.columns = 16;
	both[0].sample_interval = 800;
	both[0].hstart = 14;
	both[0].hstop = 15;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 1), 0);

	/*
	 * The largest frame, 256 rows of 16 columns, has 4096 slots.  One port
	 * takes the whole of column 15 (256 slots, the last of them slot 4095
	 * of the frame); another takes the start and then the end of columns 1
	 * to 14 (3584 slots).  Nothing is read or written outside the frame.
	 */
	other = shape;
	other.rows = 256;
	other.columns = 16;
	table_layouts(&both[0], &both[1], 5);
	both[0].channels = 8;
	both[0].bits = 32;
	both[0].hstart = 15;
	both[0].hstop = 15;
	both[0].offset = 1;
	both[0].sample_interval = 4096;
	both[1].channels = 8;
	both[1].bits = 32;
	both[1].hstart = 1;
	both[1].hstop = 14;
	both[1].offset = 1;
	both[1].sample_interval = 4096;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 2), 0);
	both[1].offset = 3329;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 2), 0);
	both[1].offset = 3330;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 2), EINVAL);
	both[0].offset = 2;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 2), EINVAL);

	/* Column 16 does not exist in a frame of 16 columns, and a block of it is refused. */
	table_layouts(&both[0], &both[1], 5);
	both[0].hstart = 16;
	both[0].hstop = 16;
	both[0].sample_interval = 800;
	other = shape;
	other.columns = 16;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 1), EINVAL);
	both[0].hstart = 15;
	both[0].hstop = 15;
	CHECK_EQ_INT(sdw_alloc_check(&other, both, 1), 0);
}

/*
 * The fixed layouts refuse a missing output on its own, and the layouts they
 * give are the table whatever the outputs held before.
 */
static void
test_fixed_outputs(void)
{
	struct sdw_dp_layout play;
	struct sdw_dp_layout capture;
	struct sdw_dp_layout want_play;
	struct sdw_dp_layout want_capture;

	shape_init();

	/* A missing frame, playback output or recording output is refused, each alone. */
	memset(&play, SENTINEL, sizeof(play));
	memset(&capture, SENTINEL, sizeof(capture));
	CHECK_EQ_INT(sdw_alloc_fixed(NULL, 6, &play, &capture), EINVAL);
	CHECK_EQ_INT(sdw_alloc_fixed(&shape, 6, NULL, &capture), EINVAL);
	CHECK_EQ_INT(sdw_alloc_fixed(&shape, 6, &play, NULL), EINVAL);
	CHECK_EQ_U32(play.offset, 0xA5A5A5A5U);
	CHECK_EQ_U32(capture.offset, 0xA5A5A5A5U);

	/* Every field is written, over whatever was there. */
	table_layouts(&want_play, &want_capture, 6);
	CHECK_EQ_INT(sdw_alloc_fixed(&shape, 6, &play, &capture), 0);
	check_layout_equal(&play, &want_play);
	check_layout_equal(&capture, &want_capture);
	CHECK_EQ_U32(play.hstart, 6);
	CHECK_EQ_U32(play.hstop, 7);
	CHECK_EQ_U32(play.offset, 1);
	CHECK_EQ_U32(capture.offset, 33);
	CHECK_EQ_U32(play.sample_interval, 400);
	CHECK_EQ_U32(capture.sample_interval, 400);
}

typedef void (*test_function_t)(void);

struct test_case {
	const char *name;
	test_function_t run;
};

static const struct test_case cases[] = {
	{ "fixed", test_fixed },
	{ "fixed-errors", test_fixed_errors },
	{ "check-invariants", test_check_invariants },
	{ "check-blocks", test_check_blocks },
	{ "check-arguments", test_check_arguments },
	{ "check-limits", test_check_limits },
	{ "fixed-outputs", test_fixed_outputs }
};

int
main(void)
{
	unsigned index;
	int failed;

	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fake_kern_reset();
		cases[index].run();
		if (fake_kern_finish() != 0) {
			fprintf(stderr, "t-alloc: %s failed\n", cases[index].name);
			failed = 1;
		}
	}
	return failed;
}
