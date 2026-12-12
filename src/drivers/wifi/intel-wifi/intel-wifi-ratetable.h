/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi rate table command of the images without firmware rate
 * control (the 8000 and 9000 families).
 *
 * On those images the driver chooses the rates.  It gives the firmware a
 * table of sixteen rates for one station: the firmware sends a frame at the
 * first rate and moves one step down the table for every retry, and builds
 * aggregates at the first rate.  This module encodes that table and the
 * rate words of the older rate format it holds.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_RATETABLE_H
#define KERN_DRIVERS_INTEL_WIFI_RATETABLE_H

#include <stddef.h>
#include <stdint.h>

#include "intel-wifi-fwapi.h"
#include "intel-wifi-rate.h"

/*
 * The rate table command: opcode 0x4e, 88 bytes.  The images list it as
 * layout 3, and the 88-byte form is the one the driver sends for it.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * commands.h (LQ_CMD) and fw/api/rs.h (struct iwl_lq_cmd, LQ_MAX_RETRY_NUM).
 */
#define INTEL_WIFI_RATETABLE_OPCODE 0x4eU
#define INTEL_WIFI_RATETABLE_LAYOUT 3U
#define INTEL_WIFI_RATETABLE_SIZE 88U
#define INTEL_WIFI_RATETABLE_STEPS 16U

/*
 * The table's colour counts modulo 8; a transmit response names the colour
 * of the table it used, so results of an older table can be told apart.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * rs.h (LQ_FLAG_COLOR_MSK).
 */
#define INTEL_WIFI_RATETABLE_COLORS 8U

/*
 * The aggregation limits the driver gives the firmware by default: the
 * time limit of one aggregate (in the firmware's unit, 4 ms), the retry
 * count above which a frame does not start an aggregate, and the most
 * frames in one aggregate.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * coex.c (LINK_QUAL_AGG_TIME_LIMIT_DEF), mvm/constants.h
 * (IWL_MVM_RS_AGG_DISABLE_START) and mvm/rs.h (LINK_QUAL_AGG_FRAME_LIMIT_DEF).
 */
#define INTEL_WIFI_RATETABLE_AGGREGATE_TIME_DEFAULT 4000U
#define INTEL_WIFI_RATETABLE_AGGREGATE_RETRY_LIMIT 3U
#define INTEL_WIFI_RATETABLE_AGGREGATE_FRAMES_MAX 63U

/* The results of the rate table module. */
enum intel_wifi_ratetable_result {
	INTEL_WIFI_RATETABLE_OK = 0,
	INTEL_WIFI_RATETABLE_INVALID = 1,
	INTEL_WIFI_RATETABLE_UNSUPPORTED = 2,
	INTEL_WIFI_RATETABLE_TRUNCATED = 3,
	INTEL_WIFI_RATETABLE_MALFORMED = 4
};

/*
 * One rate table for one station.
 *
 * rate holds the sixteen steps as rate words of the older format (use
 * drv_intel_wifi_ratetable_rate_encode()).  single_stream_start is the
 * first step that sends one spatial stream: steps before it send two.
 * single_antennas and dual_antennas are the antennas of those steps
 * (INTEL_WIFI_RATE_ANTENNA_*).  color is 0-7, use_rts asks for RTS
 * protection and single_stbc allows STBC on single-stream steps.  The
 * aggregation fields follow the defaults above; an aggregate_frame_limit of
 * 1 sends no aggregates.  A value owns nothing.
 */
struct intel_wifi_ratetable {
	uint32_t rate[INTEL_WIFI_RATETABLE_STEPS];
	uint16_t aggregate_time_limit;
	uint8_t aggregate_retry_limit;
	uint8_t aggregate_frame_limit;
	uint8_t station;
	uint8_t color;
	uint8_t use_rts;
	uint8_t single_stream_start;
	uint8_t single_antennas;
	uint8_t dual_antennas;
	uint8_t single_stbc;
	uint8_t reserved;
};

int
drv_intel_wifi_ratetable_validate(
	const struct intel_wifi_fw_api *api);

int
drv_intel_wifi_ratetable_encode(
	const struct intel_wifi_ratetable *table,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

int
drv_intel_wifi_ratetable_rate_encode(
	const struct intel_wifi_rate *rate,
	uint32_t *word);

int
drv_intel_wifi_ratetable_rate_decode(
	uint32_t word,
	struct intel_wifi_rate *rate);

#endif
