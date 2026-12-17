/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The recorder of the golden test.
 *
 * A golden test runs a fixed series of operations against the models of the
 * hardware and keeps what the driver wrote: the register writes of the
 * controller, the writes the SoundWire manager's registers saw (which carry
 * the command words to the peripherals), the writes the amplifiers received
 * and the log.  Reads and times are not kept, because the number of polls
 * depends on how fast the host runs.  The record is a text of one event per
 * line, grouped in sections that the test closes after each operation.
 *
 * With GOLDEN_RECORD=1 in the environment the record is written to the
 * expected file; otherwise it is compared with it, and the first line that
 * differs is shown with the lines around it.
 */

#ifndef ACE_TEST_GOLDEN_H
#define ACE_TEST_GOLDEN_H

#include <stdint.h>

struct sdwmodel;
struct ampspi;

/*
 * Begins a record: forgets what was kept and starts counting the models'
 * traces from their beginning.  path is the expected file.
 */
void
golden_start(
	const char *path);

/*
 * Begins a scene: a new world.  Call it after the world is made and before the
 * driver attaches; what the models and the log held before is not counted
 * from here on.  The scenes of one record follow each other in one text.
 */
void
golden_scene(
	const char *name);

/*
 * Keeps one write of the controller's registers, in the order the driver made
 * it.  Called from the register model's access function; any thread.
 */
void
golden_reg_write(
	unsigned width,
	uint32_t offset,
	uint32_t value);

/*
 * Closes a section named name with what happened since the last one.  The
 * caller keeps the models still (holds their lock) while it runs.
 */
void
golden_mark(
	const char *name,
	const struct sdwmodel *sdw,
	const struct ampspi *spi);

/*
 * Ends the record: writes the expected file or compares with it.  Returns 0 on
 * success.  A mismatch is also a failure of the fake kernel.
 */
int
golden_finish(void);

#endif
