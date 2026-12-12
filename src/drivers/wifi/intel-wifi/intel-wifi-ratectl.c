/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi host rate control.
 *
 * The rate control learns, per rate, how likely a transmission is to
 * succeed, and fits what it learned to a firmware that takes a whole rate
 * table rather than a rate per frame.
 *
 * Candidates: every rate of the link's mode up to the allowed width, both
 * stream counts the chains allow, long and (where the link allows it)
 * short guard interval, and every MCS (VHT MCS 9 at 20 MHz excluded); a
 * legacy link uses the OFDM rates, and on 2.4 GHz the CCK rates too.  Air
 * times come from the PHY's formulas (data subcarriers, bits per symbol,
 * coding rate, streams, symbol time, preamble), not from a table.
 *
 * Statistics: each transmit response walks the rate table from its first
 * step for as many steps as the frame was retried, counting one attempt at
 * each step's rate and the success at the last.  An aggregate's transmit
 * response records the aggregate's rate and table colour for its TID; the
 * block-ack notification that follows counts its sent and acknowledged
 * frames against that rate, unless the colour is no longer the current
 * table's.  At the end of every 50 ms interval with traffic, each counted
 * rate's success probability moves three quarters of the way to keep its
 * old value, and its expected throughput is recomputed from the bounded
 * probability, its air time and the average aggregate length.
 *
 * Choice: the best and second best by throughput, and the most reliable
 * single-stream rate.  A new table is produced only when they change.
 *
 * Sampling: every 20 ms the first steps of the table become a rate worth
 * learning (one faster than the best that has not been measured, else the
 * one measured longest ago, moving through MCS, streams, width and guard
 * interval next to the best), until the next block-ack notification or for
 * 20 ms, whichever comes first.  Without traffic nothing is sampled and no
 * table is produced.
 *
 * Table: three steps of the best rate, three of the second best (one MCS
 * below the best when they are the same), four of the most reliable, then
 * legacy fallback steps (24, 12 and 6 Mbit/s twice each on 5 GHz; 11, 5.5
 * and 1 Mbit/s CCK and 6 Mbit/s OFDM on 2.4 GHz).  Two streams go on
 * antennas A and B, one stream on antenna A.
 */

#include "intel-wifi-ratectl.h"
#include <kern/kcrt.h>

#include <stdint.h>

/* Marks a parameter the body does not read. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Starts the rate control of a new connection.
 *
 * Builds the candidates of the link at 20 MHz and an initial table that
 * starts near 24 Mbit/s (or the slowest single-stream MCS).  Reports
 * INVALID for a band or link mode out of range or empty chains.
 */
int
drv_intel_wifi_ratectl_init(
	struct intel_wifi_ratectl *ratectl,
	const struct wlan_link_capabilities *link,
	unsigned band,
	uint8_t chains,
	uint64_t now_ms)
{
	UNUSED_PARAMETER(ratectl);
	UNUSED_PARAMETER(link);
	UNUSED_PARAMETER(band);
	UNUSED_PARAMETER(chains);
	UNUSED_PARAMETER(now_ms);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATECTL_UNSUPPORTED;
}

/*
 * Forgets everything and turns the rate control off.
 */
void
drv_intel_wifi_ratectl_reset(
	struct intel_wifi_ratectl *ratectl)
{
	UNUSED_PARAMETER(ratectl);

	/* Not written yet: leaves the state as it is. */
}

/*
 * Widens the candidates to the link's width once the link is authorized.
 *
 * Keeps what is known of the 20 MHz rates.  Reports INVALID when the rate
 * control is off.
 */
int
drv_intel_wifi_ratectl_authorize(
	struct intel_wifi_ratectl *ratectl,
	uint64_t now_ms)
{
	UNUSED_PARAMETER(ratectl);
	UNUSED_PARAMETER(now_ms);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATECTL_UNSUPPORTED;
}

/*
 * Counts the result of one frame sent outside an aggregate.
 *
 * Reports STALE (and counts nothing) when color is not the current table's
 * and INVALID when the initial rate is not a candidate.
 */
int
drv_intel_wifi_ratectl_frame_result(
	struct intel_wifi_ratectl *ratectl,
	uint8_t color,
	uint32_t initial_rate_word,
	uint8_t retries,
	uint8_t acknowledged)
{
	UNUSED_PARAMETER(ratectl);
	UNUSED_PARAMETER(color);
	UNUSED_PARAMETER(initial_rate_word);
	UNUSED_PARAMETER(retries);
	UNUSED_PARAMETER(acknowledged);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATECTL_UNSUPPORTED;
}

/*
 * Records the rate and table colour an aggregate of one TID went out with.
 *
 * Reports INVALID for a TID above 7.
 */
int
drv_intel_wifi_ratectl_aggregate_sent(
	struct intel_wifi_ratectl *ratectl,
	uint8_t tid,
	uint8_t color,
	uint32_t initial_rate_word)
{
	UNUSED_PARAMETER(ratectl);
	UNUSED_PARAMETER(tid);
	UNUSED_PARAMETER(color);
	UNUSED_PARAMETER(initial_rate_word);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATECTL_UNSUPPORTED;
}

/*
 * Counts what the access point acknowledged of one TID's last aggregate.
 *
 * Also ends a sampling window.  Reports STALE (and counts nothing) when the
 * TID has no recorded aggregate or its colour is not the current table's.
 */
int
drv_intel_wifi_ratectl_blockack_result(
	struct intel_wifi_ratectl *ratectl,
	uint8_t tid,
	uint8_t sent,
	uint8_t acknowledged,
	uint64_t now_ms)
{
	UNUSED_PARAMETER(ratectl);
	UNUSED_PARAMETER(tid);
	UNUSED_PARAMETER(sent);
	UNUSED_PARAMETER(acknowledged);
	UNUSED_PARAMETER(now_ms);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATECTL_UNSUPPORTED;
}

/*
 * Advances the intervals to now and produces a new table when one is due.
 *
 * Sets *changed to 1 and fills table (with the next colour) when the table
 * must be sent, to 0 otherwise.  The caller fills in the station.
 */
int
drv_intel_wifi_ratectl_poll(
	struct intel_wifi_ratectl *ratectl,
	uint64_t now_ms,
	struct intel_wifi_ratetable *table,
	int *changed)
{
	UNUSED_PARAMETER(ratectl);
	UNUSED_PARAMETER(now_ms);
	UNUSED_PARAMETER(table);
	UNUSED_PARAMETER(changed);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATECTL_UNSUPPORTED;
}

/*
 * Builds the current table again, with its current colour.
 *
 * Serves a table that must be resent.  Reports INVALID when the rate
 * control is off.
 */
int
drv_intel_wifi_ratectl_table_build(
	const struct intel_wifi_ratectl *ratectl,
	struct intel_wifi_ratetable *table)
{
	UNUSED_PARAMETER(ratectl);
	UNUSED_PARAMETER(table);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATECTL_UNSUPPORTED;
}

/*
 * Sets the most frames of one aggregate the tables allow.
 *
 * 1 sends no aggregates (no transmit session); a session's window allows up
 * to min(63, window).  Marks the table changed.  Reports INVALID for 0 or
 * more than INTEL_WIFI_RATETABLE_AGGREGATE_FRAMES_MAX.
 */
int
drv_intel_wifi_ratectl_aggregate_limit(
	struct intel_wifi_ratectl *ratectl,
	uint8_t frame_limit)
{
	UNUSED_PARAMETER(ratectl);
	UNUSED_PARAMETER(frame_limit);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATECTL_UNSUPPORTED;
}

/*
 * Describes the rates the current table is built from, for the log.
 *
 * Reports INVALID when the rate control is off.
 */
int
drv_intel_wifi_ratectl_summary(
	const struct intel_wifi_ratectl *ratectl,
	struct intel_wifi_ratectl_summary *summary)
{
	UNUSED_PARAMETER(ratectl);
	UNUSED_PARAMETER(summary);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATECTL_UNSUPPORTED;
}

/*
 * Computes the air time of one MPDU at a rate, preamble included.
 *
 * Returns 0 for a rate the PHY formulas do not cover.
 */
uint32_t
drv_intel_wifi_ratectl_airtime_ns(
	const struct intel_wifi_rate *rate,
	uint32_t mpdu_bytes)
{
	UNUSED_PARAMETER(rate);
	UNUSED_PARAMETER(mpdu_bytes);

	/* Not written yet: covers no rate. */
	return 0;
}
