/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Link training of a DisplayPort output: clock recovery and channel
 * equalization.
 *
 * The source sets the receiver's link (rate, lanes, framing, spread) and
 * sends the clock recovery pattern at the weakest drive; the receiver says
 * through its status bytes whether its clock is locked and, if not, what
 * drive it wants, and the source follows until it is locked or the
 * receiver's requests stop changing.  The equalization pattern follows the
 * same way until every lane is equalized, symbol-locked and aligned.
 *
 * The receiver's DPCD and the transmitter are reached through the
 * caller's operations, so a host test's model of a sink runs the same
 * code as the kernel's link.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "drivers/gpu/amdrdna/amdrdna-hw.h"

/*
 * The places in the receiver's DPCD that training uses: the link's rate
 * and lane count, the training pattern and the lanes' drive (0x102 takes
 * the pattern and then each lane's setting, 0x103 the lanes' settings
 * alone), the spread and the coding, and the first of the six lane status,
 * sink status and drive request bytes.
 *
 * Values referenced: Linux v7.2 include/drm/display/drm_dp.h
 * (DP_LINK_BW_SET, DP_LANE_COUNT_SET, DP_TRAINING_PATTERN_SET,
 * DP_TRAINING_LANE0_SET, DP_DOWNSPREAD_CTRL, DP_MAIN_LINK_CHANNEL_CODING_SET,
 * DP_LANE0_1_STATUS, DP_ADJUST_REQUEST_LANE0_1).
 */
#define TRAIN_ADDRESS_LINK		0x100U
#define TRAIN_ADDRESS_PATTERN		0x102U
#define TRAIN_ADDRESS_LANE_SET		0x103U
#define TRAIN_ADDRESS_SPREAD		0x107U
#define TRAIN_ADDRESS_STATUS		0x202U
#define TRAIN_STATUS_BYTES		6U
#define TRAIN_ADJUST_FIRST		4U
#define TRAIN_LANES_MAX			4U

/*
 * The bytes written: enhanced framing (bit 7 of the lane count), the
 * spread on (bit 4 of 0x107) and 8b/10b coding (0x108 is 1), the clock
 * recovery pattern with the receiver's descrambling off (pattern 1, bit 5
 * is scrambling disabled), the equalization pattern byte of pattern 4 (the
 * pattern with scrambling on) and of the others (the pattern's number with
 * scrambling disabled), and training off.
 *
 * Values referenced: Linux v7.2 include/drm/display/drm_dp.h
 * (DP_ENHANCED_FRAME_CAP, DP_MAX_DOWNSPREAD, DP_SPREAD_AMP_0_5,
 * DP_SET_ANSI_8B10B, DP_TRAINING_PATTERN_1, DP_LINK_SCRAMBLING_DISABLE,
 * DP_TRAINING_PATTERN_4, DP_TRAINING_PATTERN_DISABLE).
 */
#define TRAIN_ENHANCED_FRAME		0x80U
#define TRAIN_SPREAD_ON			0x10U
#define TRAIN_CODING_8B10B		0x01U
#define TRAIN_PATTERN_1_BYTE		0x21U
#define TRAIN_SCRAMBLING_DISABLE	0x20U
#define TRAIN_PATTERN_4_BYTE		0x07U
#define TRAIN_PATTERN_OFF		0x00U
#define TRAIN_PATTERN_VIDEO		0U
#define TRAIN_PATTERN_CLOCK		1U
#define TRAIN_PATTERN_4			4U

/*
 * How long each phase goes on: the clock recovery rounds, the rounds on
 * the same swing before it gives up, the equalization rounds, and the swing
 * (bits 1:0 of a lane setting) that cannot be raised.
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/link/protocols/link_dp_training_8b_10b.c
 * (the clock recovery sequence and the channel equalization sequence: the
 * limits on the rounds and on the rounds with one swing) and the VESA
 * DisplayPort Standard 1.4 section 3.5.1.3 (link training).
 */
#define TRAIN_CR_LOOPS			100U
#define TRAIN_CR_SAME_SWING		5U
#define TRAIN_EQ_LOOPS			5U
#define TRAIN_SWING_FIELD		0x03U
#define TRAIN_SWING_TOP			3U

static int train_write_levels(const struct amdrdna_dp_train_ops *ops, uint32_t address, bool with_pattern, uint8_t pattern_byte, uint8_t lane_set, unsigned lanes);
static int train_start(const struct amdrdna_dp_train_ops *ops, const struct amdrdna_dp_caps *caps, const struct amdrdna_dp_link_config *config, uint8_t *lane_set);
static int train_clock(const struct amdrdna_dp_train_ops *ops, const struct amdrdna_dp_caps *caps, unsigned lanes, struct amdrdna_dp_train_result *result, bool *locked);
static int train_equalize(const struct amdrdna_dp_train_ops *ops, const struct amdrdna_dp_caps *caps, unsigned lanes, struct amdrdna_dp_train_result *result);
static bool train_late(const struct amdrdna_dp_train_ops *ops);
static void train_status_keep(struct amdrdna_dp_train_result *result, const uint8_t *status);

/*
 * Trains a link: sets the receiver and the transmitter to the link's
 * setting, drives the clock recovery pattern, then the equalization one,
 * and leaves the link trained and carrying video (ok) or says which phase
 * failed.  Training is switched off in the receiver either way.
 *
 * Gives 0 when training ran to an end, ok or not (result says which); the
 * error of a DPCD read or write or a transmitter call that failed (the
 * caller turns the link off); EINVAL for a setting that makes no sense.
 */
int
amdrdna_dp_train(
	const struct amdrdna_dp_train_ops *ops,
	const struct amdrdna_dp_caps *caps,
	const struct amdrdna_dp_link_config *config,
	struct amdrdna_dp_train_result *result)
{
	uint8_t off;
	unsigned index;
	bool locked;
	int error;
	int off_error;

	/* Starts the result empty: nothing trained, no rounds run, no status read. */
	result->ok = false;
	result->failure = AMDRDNA_DP_FAIL_NONE;
	result->lane_set = 0U;
	result->pattern = 0U;
	result->cr_loops = 0U;
	result->eq_loops = 0U;
	for (index = 0U; index < TRAIN_STATUS_BYTES; index++)
		result->status[index] = 0U;

	/* A setting the link cannot have is refused before anything is sent. */
	if (config->lanes == 0U || config->lanes > TRAIN_LANES_MAX || config->rate == 0U)
		return EINVAL;

	/* The link's setting, the pattern and the weakest drive; then the clock recovery phase. */
	locked = false;
	error = train_start(ops, caps, config, &result->lane_set);
	if (error == 0)
		error = train_clock(ops, caps, config->lanes, result, &locked);

	/* The equalization phase, when the clock is recovered. */
	if (error == 0 && locked)
		error = train_equalize(ops, caps, config->lanes, result);

	/* Training off, whatever the end was; its own error does not hide the first. */
	off = TRAIN_PATTERN_OFF;
	off_error = ops->dpcd_write(ops->owner, TRAIN_ADDRESS_PATTERN, &off, 1U);

	/* Reports the failure that came first, then the failure of switching training off. */
	if (error != 0)
		return error;
	if (off_error != 0)
		return off_error;

	/* The transmitter goes back to video once the link is trained. */
	if (result->ok) {
		error = ops->set_pattern(ops->owner, TRAIN_PATTERN_VIDEO);
		if (error != 0)
			return error;
	}

	/* Succeeded: training ran to an end. */
	return 0;
}

/*
 * Writes the lanes' setting to the receiver at an address: the pattern
 * byte first when the address takes one, then the setting once for each
 * lane.
 */
static int
train_write_levels(
	const struct amdrdna_dp_train_ops *ops,
	uint32_t address,
	bool with_pattern,
	uint8_t pattern_byte,
	uint8_t lane_set,
	unsigned lanes)
{
	uint8_t bytes[1U + TRAIN_LANES_MAX];
	unsigned count;
	unsigned lane;
	int error;

	/* The pattern byte, when the address takes one. */
	count = 0U;
	if (with_pattern) {
		bytes[count] = pattern_byte;
		count++;
	}

	/* The setting for each lane. */
	for (lane = 0U; lane < lanes; lane++) {
		bytes[count] = lane_set;
		count++;
	}

	/* Writes the bytes to the receiver. */
	error = ops->dpcd_write(ops->owner, address, bytes, count);
	if (error != 0)
		return error;

	/* Succeeded: the receiver has the pattern and the lanes' setting. */
	return 0;
}

/*
 * Starts training: the transmitter sends the clock recovery pattern at
 * the weakest drive, and the receiver is told the link's rate, lanes,
 * framing, spread and coding, then to expect the pattern with descrambling
 * off and the weakest drive on each lane.
 */
static int
train_start(
	const struct amdrdna_dp_train_ops *ops,
	const struct amdrdna_dp_caps *caps,
	const struct amdrdna_dp_link_config *config,
	uint8_t *lane_set)
{
	uint8_t link[2];
	uint8_t spread[2];
	int error;

	/* The weakest drive, and the clock recovery pattern from the transmitter. */
	*lane_set = 0U;
	error = ops->set_pattern(ops->owner, TRAIN_PATTERN_CLOCK);
	if (error != 0)
		return error;

	/* The link's rate and lane count (with enhanced framing when the receiver has it). */
	link[0] = config->rate;
	link[1] = (uint8_t)config->lanes;
	if (caps->enhanced_frame)
		link[1] |= TRAIN_ENHANCED_FRAME;
	error = ops->dpcd_write(ops->owner, TRAIN_ADDRESS_LINK, link, 2U);
	if (error != 0)
		return error;

	/* The spread and the coding. */
	spread[0] = 0U;
	if (caps->downspread)
		spread[0] = TRAIN_SPREAD_ON;
	spread[1] = TRAIN_CODING_8B10B;
	error = ops->dpcd_write(ops->owner, TRAIN_ADDRESS_SPREAD, spread, 2U);
	if (error != 0)
		return error;

	/* The weakest drive on the transmitter, then the pattern and the lanes' setting on the receiver. */
	error = ops->set_lanes(ops->owner, *lane_set);
	if (error != 0)
		return error;
	error = train_write_levels(ops, TRAIN_ADDRESS_PATTERN, true, TRAIN_PATTERN_1_BYTE, *lane_set, config->lanes);
	if (error != 0)
		return error;

	/* Succeeded: both ends are set for the clock recovery pattern. */
	return 0;
}

/* Keeps the status bytes just read as the result's last. */
static void
train_status_keep(
	struct amdrdna_dp_train_result *result,
	const uint8_t *status)
{
	unsigned index;

	/* One byte after another. */
	for (index = 0U; index < TRAIN_STATUS_BYTES; index++)
		result->status[index] = status[index];
}

/* Tells whether the training's time is up. */
static bool
train_late(
	const struct amdrdna_dp_train_ops *ops)
{
	uint64_t now;

	/* No deadline set: never late. */
	if (ops->deadline_us == 0U)
		return false;

	/* Reads the clock to set against the deadline. */
	now = ops->now_us(ops->owner);

	/* A clock past the deadline means the time is up. */
	if (now > ops->deadline_us)
		return true;

	/* The deadline is still ahead. */
	return false;
}

/*
 * Says in the result that clock recovery failed, with the kind the last
 * status read shows; a failure before any status was read counts as lane 0.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/link/protocols/link_dp_training.c
 * (dp_get_cr_failure).
 */
static void
train_cr_failure(
	struct amdrdna_dp_train_result *result,
	unsigned lanes)
{
	uint8_t failure;

	/* The kind the lane status shows; a status that shows none (not read yet) is lane 0. */
	failure = amdrdna_dp_cr_failure(result->status, lanes);
	if (failure == AMDRDNA_DP_FAIL_NONE)
		failure = AMDRDNA_DP_FAIL_CR_LANE0;
	result->failure = failure;
}

/*
 * The clock recovery phase: after each wait the receiver's status is read;
 * the phase ends when every used lane has its clock, or fails when the
 * highest swing was already driven, the receiver keeps asking for the same
 * swing, the rounds run out or the time does.
 */
static int
train_clock(
	const struct amdrdna_dp_train_ops *ops,
	const struct amdrdna_dp_caps *caps,
	unsigned lanes,
	struct amdrdna_dp_train_result *result,
	bool *locked)
{
	uint8_t status[TRAIN_STATUS_BYTES];
	uint8_t next;
	unsigned same_swing;
	unsigned loop;
	bool late;
	bool done;
	int error;

	/* Rounds, until the clock is recovered or the phase fails. */
	same_swing = 0U;
	for (loop = 1U; loop <= TRAIN_CR_LOOPS; loop++) {
		/* Time's up before the round begins: the phase fails (the rounds counted are those begun). */
		late = train_late(ops);
		if (late) {
			train_cr_failure(result, lanes);
			return 0;
		}

		/* Counts the round about to begin. */
		result->cr_loops = (uint16_t)loop;

		/* The receiver's time to lock, and then its status. */
		ops->wait(ops->owner, amdrdna_dp_cr_wait_us(caps->revision, caps->aux_interval));
		error = ops->dpcd_read(ops->owner, TRAIN_ADDRESS_STATUS, status, TRAIN_STATUS_BYTES);
		if (error != 0)
			return error;
		train_status_keep(result, status);

		/* Every used lane has its clock: on to equalization. */
		done = amdrdna_dp_cr_done(status, lanes);
		if (done) {
			*locked = true;
			return 0;
		}

		/* The highest swing was already driven and the clock is still not there. */
		if ((result->lane_set & TRAIN_SWING_FIELD) == TRAIN_SWING_TOP) {
			train_cr_failure(result, lanes);
			return 0;
		}

		/* The receiver keeps asking for the swing already driven: a few rounds, and then no hope. */
		next = amdrdna_dp_lane_set(status + TRAIN_ADJUST_FIRST, lanes);
		if ((next & TRAIN_SWING_FIELD) == (result->lane_set & TRAIN_SWING_FIELD)) {
			same_swing++;
			if (same_swing == TRAIN_CR_SAME_SWING) {
				train_cr_failure(result, lanes);
				return 0;
			}
		} else {
			same_swing = 0U;
		}

		/* The drive the receiver asked for, on the transmitter and the receiver. */
		result->lane_set = next;
		error = ops->set_lanes(ops->owner, next);
		if (error != 0)
			return error;
		error = train_write_levels(ops, TRAIN_ADDRESS_LANE_SET, false, 0U, next, lanes);
		if (error != 0)
			return error;
	}

	/* The rounds ran out. */
	train_cr_failure(result, lanes);
	return 0;
}

/*
 * The equalization phase: the pattern the receiver can take (the longest)
 * is sent, and after each wait the receiver's status is read; the phase
 * ends when every used lane is equalized, symbol-locked and aligned, or
 * fails when a lane loses its clock, the rounds run out or the time does.
 */
static int
train_equalize(
	const struct amdrdna_dp_train_ops *ops,
	const struct amdrdna_dp_caps *caps,
	unsigned lanes,
	struct amdrdna_dp_train_result *result)
{
	uint8_t status[TRAIN_STATUS_BYTES];
	uint8_t pattern_byte;
	unsigned pattern;
	unsigned loop;
	bool late;
	bool done;
	int error;

	/* Failed until the lanes are equalized: a time or rounds that run out are the plain kind. */
	result->failure = AMDRDNA_DP_FAIL_EQ;

	/* The pattern, on the transmitter and, with the lanes' setting, on the receiver. */
	pattern = amdrdna_dp_eq_pattern(caps);
	result->pattern = (uint8_t)pattern;
	error = ops->set_pattern(ops->owner, pattern);
	if (error != 0)
		return error;
	pattern_byte = (uint8_t)(pattern | TRAIN_SCRAMBLING_DISABLE);
	if (pattern == TRAIN_PATTERN_4)
		pattern_byte = TRAIN_PATTERN_4_BYTE;
	error = train_write_levels(ops, TRAIN_ADDRESS_PATTERN, true, pattern_byte, result->lane_set, lanes);
	if (error != 0)
		return error;

	/* Rounds, until every lane is equalized or the phase fails. */
	for (loop = 1U; loop <= TRAIN_EQ_LOOPS; loop++) {
		/* Time's up before the round begins: the phase fails. */
		late = train_late(ops);
		if (late)
			return 0;
		result->eq_loops = (uint16_t)loop;

		/* The receiver's time to equalize, and then its status. */
		ops->wait(ops->owner, amdrdna_dp_eq_wait_us(caps->aux_interval));
		error = ops->dpcd_read(ops->owner, TRAIN_ADDRESS_STATUS, status, TRAIN_STATUS_BYTES);
		if (error != 0)
			return error;
		train_status_keep(result, status);

		/* A lane that lost its clock fails the phase. */
		done = amdrdna_dp_cr_done(status, lanes);
		if (!done) {
			result->failure = amdrdna_dp_eq_cr_failure(status);
			return 0;
		}

		/* Every lane equalized, symbol-locked and aligned: the link is trained. */
		done = amdrdna_dp_eq_done(status, lanes);
		if (done) {
			result->ok = true;
			result->failure = AMDRDNA_DP_FAIL_NONE;
			return 0;
		}

		/* Another round with the drive the receiver asked for. */
		result->lane_set = amdrdna_dp_lane_set(status + TRAIN_ADJUST_FIRST, lanes);
		error = ops->set_lanes(ops->owner, result->lane_set);
		if (error != 0)
			return error;
		error = train_write_levels(ops, TRAIN_ADDRESS_LANE_SET, false, 0U, result->lane_set, lanes);
		if (error != 0)
			return error;
	}

	/* The rounds ran out: equalization failed. */
	return 0;
}
