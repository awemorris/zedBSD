/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi host rate control for the images without firmware rate
 * control (the 8000 and 9000 families).
 *
 * The rate control keeps, for every rate the link could use, how often a
 * transmission at that rate succeeded, and from it the throughput that rate
 * can be expected to give.  It turns the best rates into the firmware's rate
 * table and now and then samples a rate it knows little about.  It is a pure
 * algorithm: the caller gives it every transmit result and the time, and
 * sends the tables it produces; it takes no lock, reads no clock and
 * allocates nothing.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_RATECTL_H
#define KERN_DRIVERS_INTEL_WIFI_RATECTL_H

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/net/wlan-link.h>

#include "intel-wifi-rate.h"
#include "intel-wifi-ratetable.h"

/*
 * The most rates one link has: two streams, three widths, two guard
 * intervals and ten VHT MCS give 120, fewer for HT and legacy links.
 */
#define INTEL_WIFI_RATECTL_CANDIDATES_MAX 128U

/*
 * The statistics interval and the sampling interval.
 *
 * Values referenced: Linux 7.2 net/mac80211/rc80211_minstrel_ht.c
 * (minstrel_ht_alloc: update_interval of HZ / 20) and
 * net/mac80211/rc80211_minstrel_ht.h (MINSTREL_SAMPLE_INTERVAL).
 */
#define INTEL_WIFI_RATECTL_INTERVAL_MS 50U
#define INTEL_WIFI_RATECTL_SAMPLE_MS 20U

/*
 * The bounds of the success probability in the throughput estimate: below
 * 10 percent a rate is worth nothing, and above 90 percent it counts as 90.
 *
 * Values referenced: Linux 7.2 net/mac80211/rc80211_minstrel_ht.c
 * (minstrel_ht_get_tp_avg).
 */
#define INTEL_WIFI_RATECTL_PROBABILITY_FLOOR_PPM 100000U
#define INTEL_WIFI_RATECTL_PROBABILITY_CAP_PPM 900000U

/*
 * The weight of the old value in the success probability's moving average:
 * three quarters.  This is this driver's choice.
 */
#define INTEL_WIFI_RATECTL_PROBABILITY_OLD_WEIGHT 3U
#define INTEL_WIFI_RATECTL_PROBABILITY_WEIGHT_DIVISOR 4U

/*
 * The weight of the old value in the moving average of the aggregate
 * length: 96 of 128.
 *
 * Values referenced: Linux 7.2 net/mac80211/rc80211_minstrel_ht.h
 * (EWMA_LEVEL, EWMA_DIV).
 */
#define INTEL_WIFI_RATECTL_AGGREGATE_OLD_WEIGHT 96U
#define INTEL_WIFI_RATECTL_AGGREGATE_WEIGHT_DIVISOR 128U

/*
 * The shape of the rate table: three steps of the best rate, three of the
 * second best, four of the most reliable single-stream rate, and the rest
 * falling back through legacy rates.  Each step is one transmission
 * attempt; RETRIES_PER_STEP is how many consecutive steps each legacy
 * fall-back rate takes on the 5 GHz band.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * constants.h (IWL_MVM_RS_INITIAL_MIMO_NUM_RATES,
 * IWL_MVM_RS_INITIAL_SISO_NUM_RATES, IWL_MVM_RS_INITIAL_LEGACY_NUM_RATES,
 * IWL_MVM_RS_HT_VHT_RETRIES_PER_RATE).
 */
#define INTEL_WIFI_RATECTL_BEST_STEPS 3U
#define INTEL_WIFI_RATECTL_SECOND_STEPS 3U
#define INTEL_WIFI_RATECTL_RELIABLE_STEPS 4U
#define INTEL_WIFI_RATECTL_RETRIES_PER_STEP 2U

/* The length of the MPDU the throughput estimate is computed for. */
#define INTEL_WIFI_RATECTL_REFERENCE_MPDU_BYTES 1500U

/* The index that names no candidate. */
#define INTEL_WIFI_RATECTL_NONE 0xffffU

/* The results of the rate control. */
enum intel_wifi_ratectl_result {
	INTEL_WIFI_RATECTL_OK = 0,
	INTEL_WIFI_RATECTL_INVALID = 1,
	INTEL_WIFI_RATECTL_UNSUPPORTED = 2,
	INTEL_WIFI_RATECTL_STALE = 3
};

/* Where the rate control stands. */
enum intel_wifi_ratectl_state {
	INTEL_WIFI_RATECTL_OFF = 0,
	INTEL_WIFI_RATECTL_RUN = 1,
	INTEL_WIFI_RATECTL_SAMPLE = 2
};

/*
 * One rate the link could use, and what is known of it.
 *
 * rate is the rate and rate_word its word of the older format.
 * airtime_ns is the air time of one reference MPDU at that rate.
 * success_ppm is the moving average of the success probability in parts
 * per million and throughput_kbps the throughput it predicts.  The interval
 * counters collect the current statistics interval's attempts and
 * successes; last_sampled_ms is when the rate was last sampled, and
 * measured says whether any interval has counted it.
 */
struct intel_wifi_ratectl_candidate {
	struct intel_wifi_rate rate;
	uint32_t rate_word;
	uint32_t airtime_ns;
	uint32_t success_ppm;
	uint32_t throughput_kbps;
	uint32_t interval_attempts;
	uint32_t interval_successes;
	uint64_t last_sampled_ms;
	uint8_t measured;
	uint8_t reserved[3];
};

/*
 * The rate and table colour the last aggregate of one TID went out with,
 * which a later block-ack notification of the 8000 family is counted
 * against.
 */
struct intel_wifi_ratectl_aggregate {
	uint32_t rate_word;
	uint8_t color;
	uint8_t valid;
	uint8_t reserved[2];
};

/*
 * The rate control of one station.
 *
 * candidate holds the rates the link may use now in its first
 * candidate_count entries; init also builds the rates of the widths above
 * 20 MHz behind them (an entry with a nonzero airtime_ns beyond
 * candidate_count is such a waiting rate), and authorize only raises
 * candidate_count to take them in.  best, second and reliable are the
 * indexes the current table is built from, sampling the index being sampled
 * (INTEL_WIFI_RATECTL_NONE when none).  color is the colour of the table
 * sent last and table_changed says a new table waits to be sent.
 * interval_start_ms, next_sample_ms and sample_end_ms drive the two
 * intervals.  aggregate_frames_x256 is the moving average of the aggregate
 * length in 1/256 of a frame.  width_limit is 20 MHz until the link is
 * authorized, then the link's width.  stbc_allowed is 1 when the link
 * allows space-time block coding and the radio has two transmit chains, so
 * the single-stream steps of a table may use it.  An instance lives in the
 * controller for one connection and is reset when it ends.
 */
struct intel_wifi_ratectl {
	struct intel_wifi_ratectl_candidate candidate[INTEL_WIFI_RATECTL_CANDIDATES_MAX];
	struct intel_wifi_ratectl_aggregate last_aggregate[WLAN_TID_DATA_COUNT];
	uint64_t interval_start_ms;
	uint64_t next_sample_ms;
	uint64_t sample_end_ms;
	uint32_t aggregate_frames_x256;
	uint16_t candidate_count;
	uint16_t best;
	uint16_t second;
	uint16_t reliable;
	uint16_t sampling;
	uint8_t state;
	uint8_t color;
	uint8_t table_changed;
	uint8_t band;
	uint8_t chains;
	uint8_t mode;
	uint8_t link_width;
	uint8_t width_limit;
	uint8_t aggregate_frame_limit;
	uint8_t stbc_allowed;
};

/*
 * The rates the current table is built from, for the log: the best, the
 * second best and the most reliable, with their success probabilities.
 */
struct intel_wifi_ratectl_summary {
	struct intel_wifi_rate best;
	struct intel_wifi_rate second;
	struct intel_wifi_rate reliable;
	uint32_t best_success_ppm;
	uint32_t second_success_ppm;
	uint32_t reliable_success_ppm;
};

int
drv_intel_wifi_ratectl_init(
	struct intel_wifi_ratectl *ratectl,
	const struct wlan_link_capabilities *link,
	unsigned band,
	uint8_t chains,
	uint64_t now_ms);

void
drv_intel_wifi_ratectl_reset(
	struct intel_wifi_ratectl *ratectl);

int
drv_intel_wifi_ratectl_authorize(
	struct intel_wifi_ratectl *ratectl,
	uint64_t now_ms);

int
drv_intel_wifi_ratectl_frame_result(
	struct intel_wifi_ratectl *ratectl,
	uint8_t color,
	uint32_t initial_rate_word,
	uint8_t retries,
	uint8_t acknowledged);

int
drv_intel_wifi_ratectl_aggregate_sent(
	struct intel_wifi_ratectl *ratectl,
	uint8_t tid,
	uint8_t color,
	uint32_t initial_rate_word);

int
drv_intel_wifi_ratectl_blockack_result(
	struct intel_wifi_ratectl *ratectl,
	uint8_t tid,
	uint8_t sent,
	uint8_t acknowledged,
	uint64_t now_ms);

int
drv_intel_wifi_ratectl_poll(
	struct intel_wifi_ratectl *ratectl,
	uint64_t now_ms,
	struct intel_wifi_ratetable *table,
	int *changed);

int
drv_intel_wifi_ratectl_table_build(
	const struct intel_wifi_ratectl *ratectl,
	struct intel_wifi_ratetable *table);

int
drv_intel_wifi_ratectl_aggregate_limit(
	struct intel_wifi_ratectl *ratectl,
	uint8_t frame_limit);

int
drv_intel_wifi_ratectl_summary(
	const struct intel_wifi_ratectl *ratectl,
	struct intel_wifi_ratectl_summary *summary);

uint32_t
drv_intel_wifi_ratectl_airtime_ns(
	const struct intel_wifi_rate *rate,
	uint32_t mpdu_bytes);

#endif
