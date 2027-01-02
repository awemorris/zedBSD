/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the pins of the boxes that stay with the viewport
 * (layout/pin.c): a sticky box's move against the viewport, worked out from
 * a pin (layout_pin_sticky and layout_pin_shift) for any scroll, must be the
 * move the sticky pass makes for that scroll.  The pass's own formula (one
 * axis: the trail offset first, so that the lead one wins, then the limits)
 * is written out here as the reference, and both are run over random boxes,
 * viewports, offsets and scrolls, and over hand-made corners.  A box that
 * sticks to a rolled scroller (layout_pin_rolled) is checked the same way
 * against the formula at another scroll of the scroller.
 *
 *   browser-layout-pin-host-test
 *
 * Run from the repository's root by tests/browser-layout-pin-host-test.sh.
 * Prints one line per mismatch and a summary; the last line is PASS or FAIL.
 */

#include "layout/layout.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RANDOM_RUNS	1000000U
#define RANGE_SCROLL_LOW	(-(1 << 20))
#define RANGE_SCROLL_HIGH	(1 << 24)
#define RANGE_START_HIGH	(1 << 24)
#define RANGE_HEIGHT_HIGH	(1 << 16)
#define RANGE_VIEWPORT_HIGH	(1 << 16)
#define RANGE_INSET		(1 << 14)
#define RANGE_LIMIT		(1 << 16)

static unsigned checks;
static unsigned failures;

/* The generator's state (a fixed seed: the same boxes every run). */
static uint64_t random_state = 0x9E3779B97F4A7C15ULL;

/* Gives the next random number (xorshift64*). */
static uint64_t
random_next(void)
{
	random_state ^= random_state >> 12;
	random_state ^= random_state << 25;
	random_state ^= random_state >> 27;
	return random_state * 0x2545F4914F6CDD1DULL;
}

/* Gives a random number between two bounds, both included. */
static int32_t
random_between(int32_t low, int32_t high)
{
	uint64_t span;

	span = (uint64_t)((int64_t)high - (int64_t)low + 1);
	return (int32_t)((int64_t)low + (int64_t)(random_next() % span));
}

/* The sticky pass's keeping of a shift between two limits. */
static layout_unit
reference_clamp(layout_unit shift, layout_unit low, layout_unit high)
{
	if (shift > high)
		shift = high;
	if (shift < low)
		shift = low;
	return shift;
}

/*
 * The sticky pass's formula for one axis against a scrollport: the border
 * box from start to end, the scrollport from port_start to port_end, the
 * offsets already resolved (has_lead, has_trail), the containing block's
 * content box less the box's margins from limit_start to limit_end.
 */
static layout_unit
reference_axis(layout_unit start, layout_unit end, layout_unit port_start, layout_unit port_end,
    int has_lead, layout_unit lead_inset, int has_trail, layout_unit trail_inset, layout_unit limit_start, layout_unit limit_end)
{
	layout_unit moved;

	moved = 0;
	if (has_trail && end > port_end - trail_inset)
		moved = port_end - trail_inset - end;
	if (has_lead && start + moved < port_start + lead_inset)
		moved = port_start + lead_inset - start;
	if (moved != 0)
		moved = reference_clamp(moved, limit_start - start < 0 ? limit_start - start : 0, limit_end - end > 0 ? limit_end - end : 0);
	return moved;
}

/* Compares the pin with the reference for one box and one scroll. */
static void
compare(const char *what, layout_unit scroll, layout_unit start, layout_unit end, layout_unit viewport,
    int has_lead, layout_unit lead_inset, int has_trail, layout_unit trail_inset, layout_unit limit_start, layout_unit limit_end)
{
	struct layout_pin pin;
	layout_unit expected;
	layout_unit got;

	/* The pass's move against the viewport shown at this scroll. */
	expected = reference_axis(start, end, scroll, scroll + viewport, has_lead, lead_inset, has_trail, trail_inset, limit_start, limit_end);

	/* The pin's move. */
	layout_pin_sticky(&pin, start, end, viewport, has_lead, lead_inset, has_trail, trail_inset, limit_start, limit_end);
	got = layout_pin_shift(&pin, scroll);

	/* They must be the same. */
	checks++;
	if (got != expected) {
		failures++;
		if (failures <= 20)
			printf("FAIL: %s: scroll %d start %d end %d viewport %d lead %d/%d trail %d/%d limit %d..%d: pin %d, pass %d\n",
			    what, (int)scroll, (int)start, (int)end, (int)viewport, has_lead, (int)lead_inset, has_trail, (int)trail_inset,
			    (int)limit_start, (int)limit_end, (int)got, (int)expected);
	}
}

/*
 * Compares a roll's sticky pin with the reference for one box in a scroller:
 * the box and its containing block stand at start and limit_start when the
 * content was laid out at rolled, and move up with the content at another
 * scroll.  With port_block the containing block is the scroller itself,
 * whose content box stays where it is.
 */
static void
compare_rolled(int port_block, layout_unit rolled, layout_unit at, layout_unit port_top, layout_unit port_height, layout_unit start, layout_unit end,
    int has_lead, layout_unit lead_inset, int has_trail, layout_unit trail_inset, layout_unit limit_start, layout_unit limit_end)
{
	struct layout_pin pin;
	layout_unit port_bottom;
	layout_unit on;
	layout_unit limit_on;
	layout_unit expected;
	layout_unit got;

	/* The pin as the roll makes it, the box moved as the pass moves it at the scroll of the layout. */
	port_bottom = port_top + port_height;
	memset(&pin, 0, sizeof(pin));
	pin.kind = LAYOUT_PIN_ROLL_STICKY;
	pin.has_lead = has_lead;
	pin.has_trail = has_trail;
	pin.lead = port_top + lead_inset - start - rolled;
	pin.trail = port_bottom - trail_inset - end - rolled;
	pin.port_block = port_block;
	pin.low = limit_start - start;
	pin.high = limit_end - end;
	if (!port_block && pin.low > 0)
		pin.low = 0;
	if (!port_block && pin.high < 0)
		pin.high = 0;
	pin.rolled = rolled;
	pin.baked = reference_axis(start, end, port_top, port_bottom, has_lead, lead_inset, has_trail, trail_inset, limit_start, limit_end);

	/* Nothing moves at the scroll of the layout. */
	checks++;
	if (layout_pin_rolled(&pin, rolled) != 0) {
		failures++;
		if (failures <= 20)
			printf("FAIL: rolled: moved at its own scroll %d\n", (int)rolled);
	}

	/* Where the pass puts the box at the other scroll, and where the pin moves the painted one. */
	on = at - rolled;
	limit_on = port_block ? 0 : on;
	expected = start - on + reference_axis(start - on, end - on, port_top, port_bottom, has_lead, lead_inset, has_trail, trail_inset,
	    limit_start - limit_on, limit_end - limit_on);
	got = start + pin.baked - layout_pin_rolled(&pin, at);
	checks++;
	if (got != expected) {
		failures++;
		if (failures <= 20)
			printf("FAIL: rolled: from %d to %d start %d end %d port %d+%d lead %d/%d trail %d/%d limit %d..%d: pin %d, pass %d\n",
			    (int)rolled, (int)at, (int)start, (int)end, (int)port_top, (int)port_height, has_lead, (int)lead_inset, has_trail,
			    (int)trail_inset, (int)limit_start, (int)limit_end, (int)got, (int)expected);
	}
}

/* Runs one box over a spread of scrolls. */
static void
sweep(const char *what, layout_unit start, layout_unit end, layout_unit viewport,
    int has_lead, layout_unit lead_inset, int has_trail, layout_unit trail_inset, layout_unit limit_start, layout_unit limit_end)
{
	layout_unit scroll;

	/* From above the box to far below it, in steps. */
	for (scroll = start - 3 * viewport - 64; scroll < end + 3 * viewport + 64; scroll += 37)
		compare(what, scroll, start, end, viewport, has_lead, lead_inset, has_trail, trail_inset, limit_start, limit_end);
}

/* The hand-made corners. */
static void
corners(void)
{
	layout_unit viewport;

	viewport = 400 * LAYOUT_UNIT;

	/* A top offset only: before it holds, while it holds, after the parent's box ends. */
	sweep("top only", 300 * LAYOUT_UNIT, 380 * LAYOUT_UNIT, viewport, 1, 10 * LAYOUT_UNIT, 0, 0, 300 * LAYOUT_UNIT, 1500 * LAYOUT_UNIT);

	/* A bottom offset only. */
	sweep("bottom only", 2000 * LAYOUT_UNIT, 2080 * LAYOUT_UNIT, viewport, 0, 0, 1, 0, 1500 * LAYOUT_UNIT, 2100 * LAYOUT_UNIT);

	/* Both: a gap between where each acts, and both acting (a box taller than what is left). */
	sweep("top and bottom", 1200 * LAYOUT_UNIT, 1280 * LAYOUT_UNIT, viewport, 1, 20 * LAYOUT_UNIT, 1, 20 * LAYOUT_UNIT, 300 * LAYOUT_UNIT, 2300 * LAYOUT_UNIT);
	sweep("tall box", 1000 * LAYOUT_UNIT, 1900 * LAYOUT_UNIT, viewport, 1, 20 * LAYOUT_UNIT, 1, 20 * LAYOUT_UNIT, 300 * LAYOUT_UNIT, 2300 * LAYOUT_UNIT);

	/* A box larger than its parent's content box (the limits cross). */
	sweep("larger than the parent", 300 * LAYOUT_UNIT, 900 * LAYOUT_UNIT, viewport, 1, 0, 0, 0, 300 * LAYOUT_UNIT, 500 * LAYOUT_UNIT);

	/* Negative offsets. */
	sweep("negative top", 800 * LAYOUT_UNIT, 880 * LAYOUT_UNIT, viewport, 1, -30 * LAYOUT_UNIT, 0, 0, 0, 6000 * LAYOUT_UNIT);
	sweep("negative bottom", 800 * LAYOUT_UNIT, 880 * LAYOUT_UNIT, viewport, 0, 0, 1, -30 * LAYOUT_UNIT, 0, 6000 * LAYOUT_UNIT);

	/* No offsets: it never moves. */
	sweep("none", 800 * LAYOUT_UNIT, 880 * LAYOUT_UNIT, viewport, 0, 0, 0, 0, 0, 6000 * LAYOUT_UNIT);
}

/* A fixed pin moves with the scroll from the one it was built for. */
static void
fixed_pin(void)
{
	struct layout_pin pin;
	layout_unit built;
	layout_unit scroll;

	/* The pin of a box placed at a scroll: its move is how far the scroll went from there. */
	built = 123 * LAYOUT_UNIT;
	pin.kind = LAYOUT_PIN_FIXED;
	pin.lead = -built;
	for (scroll = 0; scroll < 5000 * LAYOUT_UNIT; scroll += 977) {
		checks++;
		if (layout_pin_shift(&pin, scroll) != scroll - built) {
			failures++;
			printf("FAIL: fixed pin at scroll %d\n", (int)scroll);
		}
	}
}

int
main(void)
{
	unsigned run;
	layout_unit scroll;
	layout_unit start;
	layout_unit height;
	layout_unit end;
	layout_unit viewport;
	layout_unit lead_inset;
	layout_unit trail_inset;
	layout_unit limit_start;
	layout_unit limit_end;
	int has_lead;
	int has_trail;

	/* The hand-made corners and the fixed pin. */
	corners();
	fixed_pin();

	/* Random boxes. */
	for (run = 0; run < RANDOM_RUNS; run++) {
		scroll = random_between(RANGE_SCROLL_LOW, RANGE_SCROLL_HIGH);
		start = random_between(0, RANGE_START_HIGH);
		height = random_between(0, RANGE_HEIGHT_HIGH);
		end = start + height;
		viewport = random_between(1, RANGE_VIEWPORT_HIGH);
		lead_inset = random_between(-RANGE_INSET, RANGE_INSET);
		trail_inset = random_between(-RANGE_INSET, RANGE_INSET);
		limit_start = start + random_between(-RANGE_LIMIT, RANGE_LIMIT);
		limit_end = end + random_between(-RANGE_LIMIT, RANGE_LIMIT);
		has_lead = (int)(run & 1U);
		has_trail = (int)((run >> 1) & 1U);
		compare("random", scroll, start, end, viewport, has_lead, lead_inset, has_trail, trail_inset, limit_start, limit_end);
	}

	/* Random boxes in a rolled scroller. */
	for (run = 0; run < RANDOM_RUNS; run++) {
		scroll = random_between(-RANGE_INSET, RANGE_START_HIGH);
		viewport = random_between(1, RANGE_VIEWPORT_HIGH);
		start = random_between(-RANGE_LIMIT, RANGE_VIEWPORT_HIGH);
		height = random_between(0, RANGE_HEIGHT_HIGH);
		end = start + height;
		lead_inset = random_between(-RANGE_INSET, RANGE_INSET);
		trail_inset = random_between(-RANGE_INSET, RANGE_INSET);
		limit_start = start + random_between(-RANGE_LIMIT, RANGE_LIMIT);
		limit_end = end + random_between(-RANGE_LIMIT, RANGE_LIMIT);
		has_lead = (int)(run & 1U);
		has_trail = (int)((run >> 1) & 1U);
		compare_rolled((int)((run >> 2) & 1U), scroll, scroll + random_between(-RANGE_LIMIT, RANGE_LIMIT), random_between(-RANGE_INSET, RANGE_INSET), viewport,
		    start, end, has_lead, lead_inset, has_trail, trail_inset, limit_start, limit_end);
	}

	printf("browser-layout-pin-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
