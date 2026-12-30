/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the Gen9 external displays' node (display/xd9-node.c, taken
 * in whole so that its state can be set): the EDID and the refresh count
 * of a display it lists are given, and another id is none of its displays.
 *
 * The functions of the driver this path does not reach stay undefined at
 * the link (tests/i915-gen9-node-host-test.sh builds and runs it).
 */

#include "../../display/xd9-node.c"

#include <stdio.h>

/* The monitor's EDID (its first bytes are what is compared), and its attachment. */
#define TEST_EDID_BYTES		128U
#define TEST_GENERATION		3ULL
#define TEST_FRAME		700U

static int failures;

static void check(int ok, const char *what);

/* One thread: the node's lock does nothing. */
void
mutex_lock(
	struct mutex *mutex)
{
	(void)mutex;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	(void)mutex;
}

/* The clock stands still. */
uint64_t
clock_ticks(void)
{
	return 1000U;
}

/* A tick is a nanosecond. */
uint64_t
kern_ns_to_ticks(
	uint64_t nanoseconds)
{
	return nanoseconds;
}

uint64_t
kern_ticks_to_ns(
	uint64_t ticks)
{
	return ticks;
}

/* The pipe's frame counter, the one register read. */
uint32_t
drv_i915_xd_io_read(
	struct i915_xd_io *io,
	uint32_t reg)
{
	(void)io;
	(void)reg;
	return TEST_FRAME;
}

/* Runs the checks. */
int
main(void)
{
	static struct gpu_display_edid edid;
	struct gpu_display_refresh refresh;
	struct i915_xd9_ext *output;
	int error;

	/* Port B has a sink with an EDID, and is lit. */
	output = &i915_xd9_node_state.outputs.output[0];
	output->connected = 1;
	output->lit = 1;
	output->generation = TEST_GENERATION;
	output->edid_bytes = TEST_EDID_BYTES;
	output->edid[1] = 0xffU;

	/* Its EDID, of its attachment. */
	edid.display_id = I915_XD9_NODE_ID_FIRST;
	edid.generation = TEST_GENERATION;
	error = drv_i915_xd9_node_edid(NULL, &edid);
	check(error == 0, "the EDID of a listed display");
	check(edid.length == TEST_EDID_BYTES && edid.total == TEST_EDID_BYTES, "the EDID's length");
	check(edid.data[1] == 0xffU, "the EDID's bytes");
	edid.generation = TEST_GENERATION + 1ULL;
	error = drv_i915_xd9_node_edid(NULL, &edid);
	check(error == ESTALE, "the EDID of another attachment");

	/* Its refresh count, answered at once. */
	refresh = (struct gpu_display_refresh){ 0 };
	refresh.display_id = I915_XD9_NODE_ID_FIRST;
	error = drv_i915_xd9_node_refresh(NULL, &refresh);
	check(error == 0, "the refresh count of a listed display");

	/* A port without a sink, and an id of no port. */
	edid.display_id = I915_XD9_NODE_ID_FIRST + 1U;
	error = drv_i915_xd9_node_edid(NULL, &edid);
	check(error == ENOENT, "the EDID of a port without a sink");
	edid.display_id = I915_XD9_NODE_ID_FIRST + I915_XD9_OUTPUTS;
	error = drv_i915_xd9_node_edid(NULL, &edid);
	check(error == ENOENT, "the EDID of no port");
	refresh.display_id = I915_XD9_NODE_ID_FIRST + I915_XD9_OUTPUTS;
	error = drv_i915_xd9_node_refresh(NULL, &refresh);
	check(error == ENOENT, "the refresh count of no port");

	/* The result. */
	if (failures != 0)
		return 1;
	printf("PASS i915 gen9 node\n");
	return 0;
}

/* Counts and names a check that does not hold. */
static void
check(
	int ok,
	const char *what)
{
	/* One line per failed check. */
	if (!ok) {
		fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}
