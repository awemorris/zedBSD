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
 * coding rate, streams, symbol time, preamble), not from a table.  The
 * candidates of the widths above 20 MHz are built at the start too, but
 * stay behind the end of the active list until the link is authorized, so
 * widening the link only extends the list and moves nothing.
 *
 * Statistics: each transmit response walks the rate table from its first
 * step for as many steps as the frame was retried, counting one attempt at
 * each step's rate and the success at the last.  An aggregate's transmit
 * response records the aggregate's rate and table colour for its TID; the
 * block-ack notification that follows counts its sent and acknowledged
 * frames against that rate, unless the colour is no longer the current
 * table's.  At the end of every 50 ms interval with traffic, each counted
 * rate's success probability keeps three quarters of its old value and
 * takes a quarter of the interval's, and its expected throughput is
 * recomputed from the bounded probability, its air time and the average
 * aggregate length.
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

/*
 * The most MPDU bytes the air time formulas accept.
 *
 * A longer length is refused so that the air time of the slowest rate
 * (65535 bytes at 1 Mbit/s is about 524 ms) stays inside 32 bits.
 */
#define RATECTL_MPDU_BYTES_MAX 65535U

/*
 * The bits every PHY frame carries around the MPDU: 16 for the SERVICE
 * field and 6 for the convolutional code's tail.
 *
 * Values referenced: IEEE Std 802.11-2020, clauses "OFDM PHY
 * specification", "HT PHY specification" and "VHT PHY specification"
 * (the DATA field: SERVICE and tail bits; section numbers unverified).
 */
#define RATECTL_SERVICE_BITS 16U
#define RATECTL_TAIL_BITS 6U

/*
 * The preamble and symbol times of the legacy PHYs, in nanoseconds.
 *
 * An OFDM frame starts with 20 us of preamble and SIGNAL field and sends a
 * symbol every 4 us.  A CCK frame starts with the long preamble and PLCP
 * header, 192 us; this module assumes the long preamble for every CCK rate.
 *
 * Values referenced: IEEE Std 802.11-2020, clauses "OFDM PHY
 * specification" and "High Rate direct sequence spread spectrum (HR/DSSS)
 * PHY specification" (preamble, SIGNAL and symbol timing; section numbers
 * unverified), cross-checked against Linux 7.2 net/mac80211/airtime.c
 * (ieee80211_calc_tx_airtime_rate: 20 us OFDM preamble, 144 + 48 us long
 * CCK preamble and PLCP header) and FreeBSD 15.0 sys/net80211/
 * ieee80211_phy.c (OFDM_PREAMBLE_TIME, OFDM_SYMBOL_TIME, CCK_PREAMBLE_BITS,
 * CCK_PLCP_BITS).
 */
#define RATECTL_OFDM_PREAMBLE_NS 20000U
#define RATECTL_OFDM_SYMBOL_NS 4000U
#define RATECTL_CCK_PREAMBLE_NS 192000U

/*
 * The HT and VHT preamble and symbol times, in nanoseconds.
 *
 * The HT mixed-format preamble is the legacy training and signal fields
 * (20 us), the HT signal field (8 us) and the HT short training field
 * (4 us), 32 us, and then one 4 us long training field per spatial stream.
 * The VHT preamble is the legacy part (20 us), the first VHT signal field
 * (8 us), the short training field (4 us) and the second signal field
 * (4 us), 36 us, and then the same training fields.  A symbol lasts 4 us
 * with the long guard interval and 3.6 us with the short one, and the data
 * part is rounded up to a whole number of long symbols.
 *
 * Values referenced: IEEE Std 802.11-2020, clauses "HT PHY specification"
 * and "VHT PHY specification" (the MCS tables and timing-related
 * parameters; section numbers unverified), cross-checked against FreeBSD
 * 15.0 sys/net80211/ieee80211_phy.c (ieee80211_compute_duration_ht: HT_L_STF,
 * HT_L_LTF, HT_L_SIG, HT_SIG, HT_STF, HT_LTF) and Linux 7.2
 * net/mac80211/airtime.c (MCS_SYMBOL_TIME: 4 us and 3.6 us symbols;
 * ieee80211_get_rate_duration: 36 us plus 4 us per stream).
 */
#define RATECTL_HT_PREAMBLE_NS 32000U
#define RATECTL_VHT_PREAMBLE_NS 36000U
#define RATECTL_LTF_NS 4000U
#define RATECTL_SYMBOL_NS 4000U
#define RATECTL_SHORT_SYMBOL_NS 3600U

/*
 * The most spatial streams, MCS and width codes this module's rates have.
 *
 * Eight MCS and 20 or 40 MHz for HT, ten MCS and up to 80 MHz for VHT; one
 * or two streams for both.
 */
#define RATECTL_STREAMS_MAX 2U
#define RATECTL_HT_MCS_MAX 7U
#define RATECTL_VHT_MCS_MAX 9U
#define RATECTL_HT_WIDTH_MAX 1U
#define RATECTL_VHT_WIDTH_MAX 2U

/*
 * The time one transmission costs besides the data of its frames, in
 * nanoseconds.
 *
 * It is the contention before the transmission, the gap before the answer
 * and the answer itself: DIFS (SIFS 16 us plus two 9 us slots, 34 us), the
 * average backoff (a contention window of 15 gives 7.5 slots of 9 us,
 * 67.5 us), SIFS (16 us) and a compressed Block Ack frame (32 bytes) sent
 * at the 24 Mbit/s legacy rate (22 + 256 bits, 3 symbols of 96 bits, 20 us
 * plus 12 us, 32 us).  34 + 67.5 + 16 + 32 gives 149.5 us.
 *
 * Values referenced: IEEE Std 802.11-2020, clauses "OFDM PHY
 * specification" (aSIFSTime, aSlotTime, aCWmin) and "MAC frame formats"
 * (the Block Ack frame) (section numbers unverified).  Procedure
 * referenced: Linux 7.2 net/mac80211/rc80211_minstrel_ht.c
 * (minstrel_ht_update_caps: the fixed overhead of a transmission is the
 * frame duration of the contention and the acknowledgement).
 */
#define RATECTL_DIFS_NS 34000U
#define RATECTL_BACKOFF_NS 67500U
#define RATECTL_SIFS_NS 16000U
#define RATECTL_BLOCKACK_NS 32000U
#define RATECTL_FIXED_TIME_NS (RATECTL_DIFS_NS + RATECTL_BACKOFF_NS + RATECTL_SIFS_NS + RATECTL_BLOCKACK_NS)

/*
 * The most attempts one candidate counts in one interval.
 *
 * It keeps attempts times one million inside 64 bits when the success
 * probability is computed, however many results a caller reports.
 */
#define RATECTL_COUNT_MAX 0x00ffffffU

/*
 * The flag the controller's reserved byte holds: the link allows
 * space-time block coding on single-stream steps of a two-chain table.
 * The controller has no named field for it; a named field is to replace
 * this use of the reserved byte.
 */
#define RATECTL_FLAG_STBC 0x01U

/* The chains of the radio the rate control uses: bits 0 and 1. */
#define RATECTL_CHAINS_MASK 0x03U

/*
 * The steps of the table that hold the best, the second best and the most
 * reliable rate, and where the fallback steps start.
 */
#define RATECTL_SECOND_START INTEL_WIFI_RATECTL_BEST_STEPS
#define RATECTL_RELIABLE_START (INTEL_WIFI_RATECTL_BEST_STEPS + INTEL_WIFI_RATECTL_SECOND_STEPS)
#define RATECTL_FALLBACK_START (INTEL_WIFI_RATECTL_BEST_STEPS + INTEL_WIFI_RATECTL_SECOND_STEPS + INTEL_WIFI_RATECTL_RELIABLE_STEPS)

/*
 * The ways a rate neighbours another when sampling looks for one to learn:
 * the next MCS, one more stream, the next width, the short guard interval.
 */
enum ratectl_neighbour {
	RATECTL_NEIGHBOUR_MCS = 0,
	RATECTL_NEIGHBOUR_STREAMS = 1,
	RATECTL_NEIGHBOUR_WIDTH = 2,
	RATECTL_NEIGHBOUR_GUARD = 3,
	RATECTL_NEIGHBOUR_COUNT = 4
};

/*
 * One legacy rate of the fallback steps at the end of the table.
 *
 * kind says CCK or OFDM and legacy_index which of the twelve legacy rates.
 */
struct ratectl_fallback {
	uint8_t kind;
	uint8_t legacy_index;
};

/*
 * The speeds of the twelve legacy rates in units of 500 kbit/s, in the
 * order of struct intel_wifi_rate's legacy_index: 1, 2, 5.5 and 11 Mbit/s
 * (CCK), then 6, 9, 12, 18, 24, 36, 48 and 54 Mbit/s (OFDM).
 *
 * Values referenced: IEEE Std 802.11-2020, clauses "OFDM PHY
 * specification" and "High Rate direct sequence spread spectrum (HR/DSSS)
 * PHY specification" (the data rates; section numbers unverified).
 */
static const uint8_t ratectl_legacy_units[INTEL_WIFI_RATE_LEGACY_COUNT] = {
	2U, 4U, 11U, 22U,
	12U, 18U, 24U, 36U, 48U, 72U, 96U, 108U
};

/*
 * The data subcarriers of a 20, 40 and 80 MHz channel for HT and VHT.
 *
 * Values referenced: IEEE Std 802.11-2020, clauses "HT PHY specification"
 * and "VHT PHY specification" (the MCS tables: N_SD; section numbers
 * unverified), cross-checked against Linux 7.2 net/mac80211/airtime.c
 * (BW2VBPS rows and MCS groups: 26, 52, 117 data bits per symbol at the
 * lowest MCS, which are 52, 108 and 234 subcarriers of one bit at rate 1/2).
 */
static const uint16_t ratectl_subcarriers[3] = {
	52U, 108U, 234U
};

/*
 * The coded bits per subcarrier, and the coding rate as a numerator and a
 * denominator, of HT MCS 0-7 (per stream) and VHT MCS 0-9: BPSK, QPSK,
 * QPSK, 16-QAM, 16-QAM, 64-QAM, 64-QAM, 64-QAM, 256-QAM and 256-QAM, at
 * rates 1/2, 1/2, 3/4, 1/2, 3/4, 2/3, 3/4, 5/6, 3/4 and 5/6.
 *
 * Values referenced: IEEE Std 802.11-2020, clauses "HT PHY specification"
 * and "VHT PHY specification" (the MCS parameter tables; section numbers
 * unverified), cross-checked against Linux 7.2 net/mac80211/airtime.c
 * (the MCS groups' data bits per symbol) and FreeBSD 15.0
 * sys/net80211/ieee80211_phy.c (ht20_bps, ht40_bps).
 */
static const uint8_t ratectl_modulation_bits[10] = {
	1U, 2U, 2U, 4U, 4U, 6U, 6U, 6U, 8U, 8U
};
static const uint8_t ratectl_coding_numerator[10] = {
	1U, 1U, 3U, 1U, 3U, 2U, 3U, 5U, 3U, 5U
};
static const uint8_t ratectl_coding_denominator[10] = {
	2U, 2U, 4U, 2U, 4U, 3U, 4U, 6U, 4U, 6U
};

/*
 * The legacy rates of the fallback steps of a 5 GHz table, each used for
 * INTEL_WIFI_RATECTL_RETRIES_PER_STEP steps: OFDM 24, 12 and 6 Mbit/s.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * constants.h (IWL_MVM_RS_INITIAL_LEGACY_NUM_RATES) for how many legacy
 * steps a table ends with; the rates are this driver's choice.
 */
static const struct ratectl_fallback ratectl_fallback_5ghz[3] = {
	{ INTEL_WIFI_RATE_OFDM, 8U },
	{ INTEL_WIFI_RATE_OFDM, 6U },
	{ INTEL_WIFI_RATE_OFDM, 4U }
};

/*
 * The legacy rates of the six fallback steps of a 2.4 GHz table, fastest
 * first: CCK 11 Mbit/s twice, OFDM 6 Mbit/s, CCK 5.5 Mbit/s and CCK 1 Mbit/s
 * twice.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * constants.h (IWL_MVM_RS_INITIAL_LEGACY_NUM_RATES) for how many legacy
 * steps a table ends with; the rates are this driver's choice.
 */
static const struct ratectl_fallback ratectl_fallback_2ghz[6] = {
	{ INTEL_WIFI_RATE_CCK, 3U },
	{ INTEL_WIFI_RATE_CCK, 3U },
	{ INTEL_WIFI_RATE_OFDM, 4U },
	{ INTEL_WIFI_RATE_CCK, 2U },
	{ INTEL_WIFI_RATE_CCK, 0U },
	{ INTEL_WIFI_RATE_CCK, 0U }
};

/* Computes the air time of a CCK frame; reports 0 for a rate that is not CCK. */
static uint32_t ratectl_airtime_cck(const struct intel_wifi_rate *rate, uint32_t mpdu_bytes);

/* Computes the air time of an OFDM frame; reports 0 for a rate that is not OFDM. */
static uint32_t ratectl_airtime_ofdm(const struct intel_wifi_rate *rate, uint32_t mpdu_bytes);

/* Computes the air time of an HT or VHT frame; reports 0 for a rate the formulas do not cover. */
static uint32_t ratectl_airtime_high(const struct intel_wifi_rate *rate, uint32_t mpdu_bytes);

/* Reports how many spatial streams a rate sends. */
static unsigned ratectl_streams(const struct intel_wifi_rate *rate);

/* Reports a rate's speed ordering key: the speed of a legacy rate, the MCS of an HT or VHT rate. */
static unsigned ratectl_order_key(const struct intel_wifi_rate *rate);

/* Says whether two rates differ only by their key (see ratectl_order_key). */
static int ratectl_same_group(const struct intel_wifi_rate *first, const struct intel_wifi_rate *second);

/* Reports how many chains a chain mask holds. */
static unsigned ratectl_chain_count(uint8_t chains);

/* Adds one rate to the end of the candidate list; keeps the list as it was if the rate cannot be used. */
static void ratectl_candidate_append(struct intel_wifi_ratectl *ratectl, const struct intel_wifi_rate *rate, unsigned *total);

/* Builds the candidates of one width and stream count: both guard intervals and every MCS. */
static void ratectl_candidates_build_group(struct intel_wifi_ratectl *ratectl, const struct wlan_link_capabilities *link, unsigned width, unsigned streams, unsigned *total);

/* Builds the HT or VHT candidates of the widths up to a limit. */
static void ratectl_candidates_build_high(struct intel_wifi_ratectl *ratectl, const struct wlan_link_capabilities *link, unsigned width_last, unsigned *total);

/* Builds the legacy candidates of the link. */
static void ratectl_candidates_build_legacy(struct intel_wifi_ratectl *ratectl, const struct wlan_link_capabilities *link, unsigned *total);

/* Finds the candidate with exactly these HT or VHT fields among the active ones. */
static unsigned ratectl_find(const struct intel_wifi_ratectl *ratectl, uint8_t kind, uint8_t streams, uint8_t width, uint16_t guard_ns, uint8_t mcs);

/* Finds the legacy candidate of a kind and index. */
static unsigned ratectl_find_legacy(const struct intel_wifi_ratectl *ratectl, uint8_t kind, uint8_t legacy_index);

/* Finds the nearest candidate above or below one in speed, within its group. */
static unsigned ratectl_adjacent(const struct intel_wifi_ratectl *ratectl, unsigned index, int upward);

/* Finds the candidate that differs from one by one more stream, the next width or the short guard interval. */
static unsigned ratectl_neighbour_find(const struct intel_wifi_ratectl *ratectl, unsigned index, unsigned way);

/* Finds the slowest candidate. */
static unsigned ratectl_slowest(const struct intel_wifi_ratectl *ratectl);

/* Chooses the best, second best and most reliable rates of a legacy link. */
static void ratectl_initial_choice_legacy(struct intel_wifi_ratectl *ratectl);

/* Chooses the best, second best and most reliable rates of an HT or VHT link. */
static void ratectl_initial_choice_high(struct intel_wifi_ratectl *ratectl);

/* Chooses the best, second best and most reliable rates a new connection starts with. */
static void ratectl_initial_choice(struct intel_wifi_ratectl *ratectl);

/* Computes a candidate's expected throughput in kbit/s from its success probability. */
static uint32_t ratectl_throughput(const struct intel_wifi_ratectl *ratectl, const struct intel_wifi_ratectl_candidate *candidate);

/* Adds attempts and successes to a candidate's interval counters. */
static void ratectl_count(struct intel_wifi_ratectl_candidate *candidate, uint32_t attempts, uint32_t successes);

/* Says whether any active candidate has an attempt in the current interval. */
static int ratectl_has_traffic(const struct intel_wifi_ratectl *ratectl);

/* Folds the finished interval into the statistics; reports whether any candidate was counted. */
static int ratectl_interval_close(struct intel_wifi_ratectl *ratectl);

/* Picks the best, second best and most reliable rates from the statistics. */
static void ratectl_select(struct intel_wifi_ratectl *ratectl);

/* Picks the candidate the next sampling window tries, or the index that names none. */
static unsigned ratectl_sample_pick(const struct intel_wifi_ratectl *ratectl);

/* Works out the rate and the candidate of every step of the current table. */
static void ratectl_steps_resolve(const struct intel_wifi_ratectl *ratectl, struct intel_wifi_rate *rate, unsigned *index);

/* Fills a table from the current rates and colour. */
static int ratectl_table_fill(const struct intel_wifi_ratectl *ratectl, struct intel_wifi_ratetable *table);

/*
 * Starts the rate control of a new connection.
 *
 * Builds the candidates of the link at 20 MHz and an initial table that
 * starts near 24 Mbit/s (or the slowest single-stream MCS).  Reports
 * INVALID for a band or link mode out of range or empty chains, and
 * UNSUPPORTED when the link leaves no usable rate at all.
 */
int
drv_intel_wifi_ratectl_init(
	struct intel_wifi_ratectl *ratectl,
	const struct wlan_link_capabilities *link,
	unsigned band,
	uint8_t chains,
	uint64_t now_ms)
{
	unsigned total;
	unsigned active;
	unsigned width_last;
	unsigned chain_count;

	/* Refuses missing arguments. */
	if (ratectl == NULL || link == NULL)
		return INTEL_WIFI_RATECTL_INVALID;

	/* Refuses a band that is neither 2.4 GHz nor 5 GHz. */
	if (band != WLAN_BAND_2GHZ && band != WLAN_BAND_5GHZ)
		return INTEL_WIFI_RATECTL_INVALID;

	/* Refuses an empty chain set and chains beyond the two the table can address. */
	if ((chains & RATECTL_CHAINS_MASK) == 0U || (chains & ~RATECTL_CHAINS_MASK) != 0U)
		return INTEL_WIFI_RATECTL_INVALID;

	/* Refuses a link mode the older rate format cannot describe; HE has no such word. */
	if (link->mode != WLAN_LINK_LEGACY &&
	    link->mode != WLAN_LINK_HT &&
	    link->mode != WLAN_LINK_VHT) {
		return INTEL_WIFI_RATECTL_INVALID;
	}

	/* Refuses a channel width code beyond 160 MHz. */
	if (link->width_code > WLAN_LINK_WIDTH_160)
		return INTEL_WIFI_RATECTL_INVALID;

	/* Starts from an empty state, so every field not set below is 0. */
	kern_memset(ratectl, 0, sizeof(*ratectl));

	/* Records the connection this rate control serves. */
	ratectl->band = (uint8_t)band;
	ratectl->chains = chains;
	ratectl->mode = link->mode;
	ratectl->link_width = link->width_code;
	ratectl->width_limit = WLAN_LINK_WIDTH_20;

	/*
	 * Remembers whether the link allows STBC on single-stream steps of a
	 * two-chain table.  The controller has no field for it yet, so the bit
	 * lives in the reserved byte (RATECTL_FLAG_STBC) until a named field
	 * replaces it.
	 */
	chain_count = ratectl_chain_count(chains);
	if ((link->flags & WLAN_LINK_TX_STBC) != 0U && chain_count == 2U)
		ratectl->reserved = RATECTL_FLAG_STBC;

	/*
	 * Builds every candidate, the widths above 20 MHz behind the 20 MHz
	 * ones.  A legacy link has no widths; an HT link stops at 40 MHz and a
	 * VHT link at 80 MHz, whatever width the link announces.
	 */
	total = 0U;
	width_last = link->width_code;
	if (link->mode == WLAN_LINK_HT && width_last > RATECTL_HT_WIDTH_MAX)
		width_last = RATECTL_HT_WIDTH_MAX;
	if (link->mode == WLAN_LINK_VHT && width_last > RATECTL_VHT_WIDTH_MAX)
		width_last = RATECTL_VHT_WIDTH_MAX;
	if (link->mode == WLAN_LINK_LEGACY)
		ratectl_candidates_build_legacy(ratectl, link, &total);
	else
		ratectl_candidates_build_high(ratectl, link, width_last, &total);

	/* Refuses a link that leaves no usable rate, leaving the controller off. */
	if (total == 0U) {
		kern_memset(ratectl, 0, sizeof(*ratectl));
		return INTEL_WIFI_RATECTL_UNSUPPORTED;
	}

	/*
	 * Makes the 20 MHz candidates active.  They come first, so the active
	 * ones are those before the first candidate of a wider channel; the rest
	 * wait behind them for the authorization.
	 */
	active = 0U;
	while (active < total &&
	       (ratectl->candidate[active].rate.kind == INTEL_WIFI_RATE_CCK ||
		ratectl->candidate[active].rate.kind == INTEL_WIFI_RATE_OFDM ||
		ratectl->candidate[active].rate.width == 0U)) {
		active++;
	}
	ratectl->candidate_count = (uint16_t)active;

	/* Chooses the rates the first table is built from. */
	ratectl_initial_choice(ratectl);

	/* Starts the intervals: the first statistics interval and the first sample are due after their lengths. */
	ratectl->interval_start_ms = now_ms;
	ratectl->next_sample_ms = now_ms + INTEL_WIFI_RATECTL_SAMPLE_MS;
	ratectl->aggregate_frames_x256 = 256U;
	ratectl->aggregate_frame_limit = 1U;
	ratectl->sampling = INTEL_WIFI_RATECTL_NONE;
	ratectl->color = 0U;
	ratectl->table_changed = 0U;

	/* Turns the rate control on. */
	ratectl->state = INTEL_WIFI_RATECTL_RUN;

	/* Succeeded: the rate control runs on the link's 20 MHz candidates. */
	return INTEL_WIFI_RATECTL_OK;
}

/*
 * Forgets everything and turns the rate control off.
 */
void
drv_intel_wifi_ratectl_reset(
	struct intel_wifi_ratectl *ratectl)
{
	/* Leaves a missing controller alone. */
	if (ratectl == NULL)
		return;

	/* Clears every field, which is the off state. */
	kern_memset(ratectl, 0, sizeof(*ratectl));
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
	unsigned count;

	/* Refuses a missing or stopped rate control. */
	if (ratectl == NULL || ratectl->state == INTEL_WIFI_RATECTL_OFF)
		return INTEL_WIFI_RATECTL_INVALID;

	/*
	 * Takes in the candidates of the wider channels that init built behind
	 * the active ones.  They are appended, so every index and statistic of
	 * the active ones stays as it was.
	 */
	count = ratectl->candidate_count;
	while (count < INTEL_WIFI_RATECTL_CANDIDATES_MAX &&
	       ratectl->candidate[count].airtime_ns != 0U) {
		count++;
	}
	ratectl->candidate_count = (uint16_t)count;

	/* Lets the sampling reach the new candidates now instead of after the wait that is running. */
	ratectl->width_limit = ratectl->link_width;
	if (ratectl->next_sample_ms > now_ms)
		ratectl->next_sample_ms = now_ms;

	/* Succeeded: the candidates of the link's width are active. */
	return INTEL_WIFI_RATECTL_OK;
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
	struct intel_wifi_rate rate[INTEL_WIFI_RATETABLE_STEPS];
	unsigned index[INTEL_WIFI_RATETABLE_STEPS];
	unsigned candidate_index;
	unsigned last_step;
	unsigned step;
	unsigned found;

	/* Refuses a missing or stopped rate control. */
	if (ratectl == NULL || ratectl->state == INTEL_WIFI_RATECTL_OFF)
		return INTEL_WIFI_RATECTL_INVALID;

	/* Ignores the result of a table that is no longer the current one. */
	if (color != ratectl->color)
		return INTEL_WIFI_RATECTL_STALE;

	/* Looks for the candidate the frame started at. */
	found = 0U;
	for (candidate_index = 0U;
	     candidate_index < ratectl->candidate_count;
	     candidate_index++) {
		if (ratectl->candidate[candidate_index].rate_word == initial_rate_word) {
			found = 1U;
			break;
		}
	}

	/* Refuses a frame that started at a rate that is not a candidate. */
	if (found == 0U)
		return INTEL_WIFI_RATECTL_INVALID;

	/* Takes the table the frame was sent with. */
	ratectl_steps_resolve(ratectl, rate, index);

	/* The table has one step per retry, so the last step the frame reached is its retry count. */
	last_step = retries;
	if (last_step > INTEL_WIFI_RATETABLE_STEPS - 1U)
		last_step = INTEL_WIFI_RATETABLE_STEPS - 1U;

	/* Counts one failed attempt at the rate of every step the frame went through. */
	for (step = 0U;
	     step < last_step;
	     step++) {
		if (index[step] != INTEL_WIFI_RATECTL_NONE)
			ratectl_count(&ratectl->candidate[index[step]], 1U, 0U);
	}

	/* Counts the attempt at the last step, and the success when the frame was acknowledged. */
	if (index[last_step] != INTEL_WIFI_RATECTL_NONE) {
		if (acknowledged != 0U)
			ratectl_count(&ratectl->candidate[index[last_step]], 1U, 1U);
		else
			ratectl_count(&ratectl->candidate[index[last_step]], 1U, 0U);
	}

	/* Succeeded: the frame is counted. */
	return INTEL_WIFI_RATECTL_OK;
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
	/* Refuses a missing or stopped rate control. */
	if (ratectl == NULL || ratectl->state == INTEL_WIFI_RATECTL_OFF)
		return INTEL_WIFI_RATECTL_INVALID;

	/* Refuses a TID that is not one of the eight data TIDs. */
	if (tid >= WLAN_TID_DATA_COUNT)
		return INTEL_WIFI_RATECTL_INVALID;

	/* Keeps what the next block-ack notification of the TID is counted against. */
	ratectl->last_aggregate[tid].rate_word = initial_rate_word;
	ratectl->last_aggregate[tid].color = color;
	ratectl->last_aggregate[tid].valid = 1U;

	/* Succeeded: the aggregate's rate and colour are kept. */
	return INTEL_WIFI_RATECTL_OK;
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
	struct intel_wifi_ratectl_aggregate *aggregate;
	uint32_t successes;
	uint64_t weighted;
	unsigned index;

	/* Refuses a missing or stopped rate control. */
	if (ratectl == NULL || ratectl->state == INTEL_WIFI_RATECTL_OFF)
		return INTEL_WIFI_RATECTL_INVALID;

	/* Refuses a TID that is not one of the eight data TIDs. */
	if (tid >= WLAN_TID_DATA_COUNT)
		return INTEL_WIFI_RATECTL_INVALID;

	/* Ignores a notification no recorded aggregate of the current table explains. */
	aggregate = &ratectl->last_aggregate[tid];
	if (aggregate->valid == 0U || aggregate->color != ratectl->color)
		return INTEL_WIFI_RATECTL_STALE;

	/* Counts the frames against the rate the aggregate went out at, if that rate is a candidate. */
	successes = acknowledged;
	if (successes > sent)
		successes = sent;
	for (index = 0U;
	     index < ratectl->candidate_count;
	     index++) {
		if (ratectl->candidate[index].rate_word == aggregate->rate_word) {
			ratectl_count(&ratectl->candidate[index], sent, successes);
			break;
		}
	}

	/*
	 * Moves the average aggregate length towards this aggregate's, in
	 * 1/256 of a frame: 96 parts of the old value and 32 of the new one.
	 * The product stays far inside 64 bits.
	 */
	weighted = (uint64_t)INTEL_WIFI_RATECTL_AGGREGATE_OLD_WEIGHT * ratectl->aggregate_frames_x256;
	weighted += (uint64_t)(INTEL_WIFI_RATECTL_AGGREGATE_WEIGHT_DIVISOR - INTEL_WIFI_RATECTL_AGGREGATE_OLD_WEIGHT) * sent * 256U;
	ratectl->aggregate_frames_x256 = (uint32_t)(weighted / INTEL_WIFI_RATECTL_AGGREGATE_WEIGHT_DIVISOR);

	/*
	 * The notification of an aggregate sent with the sampling table ends
	 * the sampling window: the table of the best rates goes out again.
	 */
	if (ratectl->state == INTEL_WIFI_RATECTL_SAMPLE) {
		ratectl->state = INTEL_WIFI_RATECTL_RUN;
		ratectl->sampling = INTEL_WIFI_RATECTL_NONE;
		ratectl->sample_end_ms = now_ms;
		ratectl->table_changed = 1U;
	}

	/* Succeeded: the notification is counted. */
	return INTEL_WIFI_RATECTL_OK;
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
	unsigned pick;
	uint8_t old_color;
	int traffic;
	int window_ended;
	int result;

	/* Refuses missing arguments and a stopped rate control. */
	if (ratectl == NULL || table == NULL || changed == NULL)
		return INTEL_WIFI_RATECTL_INVALID;
	if (ratectl->state == INTEL_WIFI_RATECTL_OFF)
		return INTEL_WIFI_RATECTL_INVALID;

	/* Reports no new table until one is made below. */
	*changed = 0;

	/*
	 * Moves the timers back when the clock did, so a window or an interval
	 * never waits for a time that has gone by.
	 */
	if (now_ms < ratectl->interval_start_ms) {
		ratectl->interval_start_ms = now_ms;
		if (ratectl->next_sample_ms > now_ms &&
		    ratectl->next_sample_ms - now_ms > INTEL_WIFI_RATECTL_SAMPLE_MS) {
			ratectl->next_sample_ms = now_ms + INTEL_WIFI_RATECTL_SAMPLE_MS;
		}
		if (ratectl->sample_end_ms > now_ms &&
		    ratectl->sample_end_ms - now_ms > INTEL_WIFI_RATECTL_SAMPLE_MS) {
			ratectl->sample_end_ms = now_ms + INTEL_WIFI_RATECTL_SAMPLE_MS;
		}
	}

	/* Notes whether any traffic was counted since the interval began; the statistics below clear that. */
	traffic = ratectl_has_traffic(ratectl);

	/* Ends a sampling window that no block-ack notification ended within its time. */
	window_ended = 0;
	if (ratectl->state == INTEL_WIFI_RATECTL_SAMPLE &&
	    now_ms >= ratectl->sample_end_ms) {
		ratectl->state = INTEL_WIFI_RATECTL_RUN;
		ratectl->sampling = INTEL_WIFI_RATECTL_NONE;
		ratectl->table_changed = 1U;
		window_ended = 1;
	}

	/* Closes the statistics interval when its time is up, and chooses the rates from what it counted. */
	if (now_ms - ratectl->interval_start_ms >= INTEL_WIFI_RATECTL_INTERVAL_MS) {
		result = ratectl_interval_close(ratectl);
		if (result != 0)
			ratectl_select(ratectl);
		ratectl->interval_start_ms = now_ms;
	}

	/*
	 * Opens a sampling window when one is due and there is traffic to learn
	 * from.  A window that ended in this call is not followed by another one
	 * at once, so the table of the best rates goes out in between.
	 */
	if (ratectl->state == INTEL_WIFI_RATECTL_RUN &&
	    now_ms >= ratectl->next_sample_ms &&
	    traffic != 0 &&
	    window_ended == 0) {
		pick = ratectl_sample_pick(ratectl);
		if (pick != INTEL_WIFI_RATECTL_NONE) {
			ratectl->state = INTEL_WIFI_RATECTL_SAMPLE;
			ratectl->sampling = (uint16_t)pick;
			ratectl->sample_end_ms = now_ms + INTEL_WIFI_RATECTL_SAMPLE_MS;
			ratectl->next_sample_ms = now_ms + INTEL_WIFI_RATECTL_SAMPLE_MS;
			ratectl->candidate[pick].last_sampled_ms = now_ms;
			ratectl->table_changed = 1U;
		}
	}

	/* Reports nothing new when no change is waiting. */
	if (ratectl->table_changed == 0U)
		return INTEL_WIFI_RATECTL_OK;

	/*
	 * Makes the table with the next colour, so results of the older table
	 * can be told apart.  A table that cannot be made leaves the colour
	 * where it was.
	 */
	old_color = ratectl->color;
	ratectl->color = (uint8_t)((ratectl->color + 1U) % INTEL_WIFI_RATETABLE_COLORS);
	result = ratectl_table_fill(ratectl, table);
	if (result != INTEL_WIFI_RATECTL_OK) {
		ratectl->color = old_color;
		return result;
	}

	/* Succeeded: a new table is ready to be sent. */
	ratectl->table_changed = 0U;
	*changed = 1;
	return INTEL_WIFI_RATECTL_OK;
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
	int result;

	/* Refuses missing arguments and a stopped rate control. */
	if (ratectl == NULL || table == NULL)
		return INTEL_WIFI_RATECTL_INVALID;
	if (ratectl->state == INTEL_WIFI_RATECTL_OFF)
		return INTEL_WIFI_RATECTL_INVALID;

	/* Fills the table from the current rates, keeping the colour. */
	result = ratectl_table_fill(ratectl, table);
	if (result != INTEL_WIFI_RATECTL_OK)
		return result;

	/* Succeeded: the table is built. */
	return INTEL_WIFI_RATECTL_OK;
}

/*
 * Sets the most frames of one aggregate the tables allow.
 *
 * 1 sends no aggregates (no transmit session); a session's window allows up
 * to min(63, window).  Marks the table changed.  Reports INVALID for 0 or
 * more than INTEL_WIFI_RATETABLE_AGGREGATE_FRAMES_MAX, and when the rate
 * control is off.
 */
int
drv_intel_wifi_ratectl_aggregate_limit(
	struct intel_wifi_ratectl *ratectl,
	uint8_t frame_limit)
{
	/* Refuses a missing or stopped rate control. */
	if (ratectl == NULL || ratectl->state == INTEL_WIFI_RATECTL_OFF)
		return INTEL_WIFI_RATECTL_INVALID;

	/* Refuses a limit the firmware does not accept. */
	if (frame_limit == 0U || frame_limit > INTEL_WIFI_RATETABLE_AGGREGATE_FRAMES_MAX)
		return INTEL_WIFI_RATECTL_INVALID;

	/* Keeps the limit for the tables to come and asks for a table that carries it. */
	ratectl->aggregate_frame_limit = frame_limit;
	ratectl->table_changed = 1U;

	/* Succeeded: the next table carries the limit. */
	return INTEL_WIFI_RATECTL_OK;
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
	/* Refuses missing arguments and a stopped rate control. */
	if (ratectl == NULL || summary == NULL)
		return INTEL_WIFI_RATECTL_INVALID;
	if (ratectl->state == INTEL_WIFI_RATECTL_OFF)
		return INTEL_WIFI_RATECTL_INVALID;

	/* Starts from an empty description, which is what a missing rate leaves. */
	kern_memset(summary, 0, sizeof(*summary));

	/* Describes the best rate. */
	if (ratectl->best < ratectl->candidate_count) {
		summary->best = ratectl->candidate[ratectl->best].rate;
		summary->best_success_ppm = ratectl->candidate[ratectl->best].success_ppm;
	}

	/* Describes the second best rate. */
	if (ratectl->second < ratectl->candidate_count) {
		summary->second = ratectl->candidate[ratectl->second].rate;
		summary->second_success_ppm = ratectl->candidate[ratectl->second].success_ppm;
	}

	/* Describes the most reliable rate. */
	if (ratectl->reliable < ratectl->candidate_count) {
		summary->reliable = ratectl->candidate[ratectl->reliable].rate;
		summary->reliable_success_ppm = ratectl->candidate[ratectl->reliable].success_ppm;
	}

	/* Succeeded: the three rates are described. */
	return INTEL_WIFI_RATECTL_OK;
}

/*
 * Computes the air time of one MPDU at a rate, preamble included.
 *
 * Returns 0 for a rate the PHY formulas do not cover (HE, 160 MHz, three or
 * more streams, an MCS or width out of range, VHT MCS 9 at 20 MHz) and for
 * an MPDU longer than 65535 bytes.
 */
uint32_t
drv_intel_wifi_ratectl_airtime_ns(
	const struct intel_wifi_rate *rate,
	uint32_t mpdu_bytes)
{
	uint32_t airtime;

	/* Refuses a missing rate and a length the 32-bit result cannot hold. */
	if (rate == NULL || mpdu_bytes > RATECTL_MPDU_BYTES_MAX)
		return 0U;

	/* Takes the formula of the rate's modulation; the others have none. */
	airtime = 0U;
	switch (rate->kind) {
	case INTEL_WIFI_RATE_CCK:
		airtime = ratectl_airtime_cck(rate, mpdu_bytes);
		break;
	case INTEL_WIFI_RATE_OFDM:
		airtime = ratectl_airtime_ofdm(rate, mpdu_bytes);
		break;
	case INTEL_WIFI_RATE_HT:
	case INTEL_WIFI_RATE_VHT:
		airtime = ratectl_airtime_high(rate, mpdu_bytes);
		break;
	default:
		break;
	}

	/* Reports the air time, 0 when no formula covers the rate. */
	return airtime;
}

/*
 * Computes the air time of a CCK frame; reports 0 for a rate that is not
 * CCK.
 *
 * The frame's bits take their length at the rate (rounded up to whole
 * microseconds) after the long preamble and PLCP header.  With the speed in
 * units of 500 kbit/s the bits of an MPDU of n bytes need 16 * n / units
 * microseconds: 1500 bytes at 5.5 Mbit/s (11 units) take 2182 us.
 */
static uint32_t
ratectl_airtime_cck(
	const struct intel_wifi_rate *rate,
	uint32_t mpdu_bytes)
{
	uint64_t micros;
	unsigned units;

	/* Refuses a legacy index that names an OFDM rate. */
	if (rate->legacy_index >= INTEL_WIFI_RATE_LEGACY_FIRST_OFDM)
		return 0U;

	/* Computes the time of the data bits, rounded up to whole microseconds. */
	units = ratectl_legacy_units[rate->legacy_index];
	micros = ((uint64_t)16U * mpdu_bytes + units - 1U) / units;

	/* Reports the preamble and the data; at most 65535 bytes at 1 Mbit/s, about 524 ms, so 32 bits hold it. */
	return RATECTL_CCK_PREAMBLE_NS + (uint32_t)micros * 1000U;
}

/*
 * Computes the air time of an OFDM frame; reports 0 for a rate that is not
 * OFDM.
 *
 * A symbol carries the rate times 4 us bits, which is twice the speed in
 * units of 500 kbit/s.  The frame has 22 bits besides the MPDU and takes
 * whole symbols after the 20 us preamble: 1500 bytes at 6 Mbit/s are 12022
 * bits, 501 symbols of 24 bits, 2024 us.
 */
static uint32_t
ratectl_airtime_ofdm(
	const struct intel_wifi_rate *rate,
	uint32_t mpdu_bytes)
{
	uint64_t bits;
	uint64_t bits_per_symbol;
	uint64_t symbols;

	/* Refuses a legacy index that names a CCK rate or none. */
	if (rate->legacy_index < INTEL_WIFI_RATE_LEGACY_FIRST_OFDM ||
	    rate->legacy_index >= INTEL_WIFI_RATE_LEGACY_COUNT) {
		return 0U;
	}

	/* Counts the bits of the frame and of one symbol. */
	bits = (uint64_t)RATECTL_SERVICE_BITS + RATECTL_TAIL_BITS + (uint64_t)8U * mpdu_bytes;
	bits_per_symbol = (uint64_t)ratectl_legacy_units[rate->legacy_index] * 2U;

	/* Rounds the symbols up. */
	symbols = (bits + bits_per_symbol - 1U) / bits_per_symbol;

	/* Reports the preamble and the symbols; at most 21846 symbols, so 32 bits hold it. */
	return RATECTL_OFDM_PREAMBLE_NS + (uint32_t)symbols * RATECTL_OFDM_SYMBOL_NS;
}

/*
 * Computes the air time of an HT or VHT frame; reports 0 for a rate the
 * formulas do not cover.
 *
 * A symbol carries subcarriers * coded bits * coding rate * streams data
 * bits.  A combination whose data bits are not a whole number (VHT MCS 9 at
 * 20 MHz) is refused.  The frame takes whole symbols; with the short guard
 * interval the symbols last 3.6 us and the data part is rounded up to a
 * whole number of 4 us symbols.  VHT 80 MHz MCS 9 with two streams and the
 * short guard interval carries 3120 bits a symbol: 1500 bytes are 4 symbols,
 * 16 us, after a 36 + 8 us preamble, 60 us.
 */
static uint32_t
ratectl_airtime_high(
	const struct intel_wifi_rate *rate,
	uint32_t mpdu_bytes)
{
	uint64_t numerator;
	uint64_t bits_per_symbol;
	uint64_t bits;
	uint64_t symbols;
	uint64_t data_ns;
	uint64_t preamble_ns;
	unsigned mcs_max;
	unsigned width_max;

	/* Takes the limits of the modulation. */
	if (rate->kind == INTEL_WIFI_RATE_HT) {
		mcs_max = RATECTL_HT_MCS_MAX;
		width_max = RATECTL_HT_WIDTH_MAX;
		preamble_ns = RATECTL_HT_PREAMBLE_NS;
	} else {
		mcs_max = RATECTL_VHT_MCS_MAX;
		width_max = RATECTL_VHT_WIDTH_MAX;
		preamble_ns = RATECTL_VHT_PREAMBLE_NS;
	}

	/* Refuses an MCS, width or stream count the formulas do not cover. */
	if (rate->mcs > mcs_max || rate->width > width_max)
		return 0U;
	if (rate->nss < 1U || rate->nss > RATECTL_STREAMS_MAX)
		return 0U;

	/* Refuses the guard intervals no PHY here has. */
	if (rate->guard_ns != 800U && rate->guard_ns != 400U)
		return 0U;

	/* Counts the data bits of one symbol, refusing a combination that is not a whole number. */
	numerator = (uint64_t)ratectl_subcarriers[rate->width] * ratectl_modulation_bits[rate->mcs];
	numerator *= ratectl_coding_numerator[rate->mcs];
	numerator *= rate->nss;
	if (numerator % ratectl_coding_denominator[rate->mcs] != 0U)
		return 0U;
	bits_per_symbol = numerator / ratectl_coding_denominator[rate->mcs];

	/* Counts the symbols of the frame, rounded up. */
	bits = (uint64_t)RATECTL_SERVICE_BITS + RATECTL_TAIL_BITS + (uint64_t)8U * mpdu_bytes;
	symbols = (bits + bits_per_symbol - 1U) / bits_per_symbol;

	/* Takes the time of the data part, rounded up to a whole long symbol for the short guard interval. */
	if (rate->guard_ns == 400U) {
		data_ns = (symbols * RATECTL_SHORT_SYMBOL_NS + RATECTL_SYMBOL_NS - 1U) / RATECTL_SYMBOL_NS;
		data_ns *= RATECTL_SYMBOL_NS;
	} else {
		data_ns = symbols * RATECTL_SYMBOL_NS;
	}

	/* Adds the preamble: its fixed part and one training field per stream. */
	preamble_ns += (uint64_t)RATECTL_LTF_NS * rate->nss;

	/* Reports the preamble and the data; at most 20165 symbols, so 32 bits hold it. */
	return (uint32_t)(preamble_ns + data_ns);
}

/* Reports how many spatial streams a rate sends. */
static unsigned
ratectl_streams(
	const struct intel_wifi_rate *rate)
{
	/* A legacy rate sends one stream. */
	if (rate->kind != INTEL_WIFI_RATE_HT && rate->kind != INTEL_WIFI_RATE_VHT)
		return 1U;

	/* Reports the streams of an HT or VHT rate. */
	return rate->nss;
}

/* Reports a rate's speed ordering key: the speed of a legacy rate, the MCS of an HT or VHT rate. */
static unsigned
ratectl_order_key(
	const struct intel_wifi_rate *rate)
{
	/* An HT or VHT rate is ordered by its MCS within its group. */
	if (rate->kind == INTEL_WIFI_RATE_HT || rate->kind == INTEL_WIFI_RATE_VHT)
		return rate->mcs;

	/* A legacy index that names no rate has no speed. */
	if (rate->legacy_index >= INTEL_WIFI_RATE_LEGACY_COUNT)
		return 0U;

	/* Reports the speed of a legacy rate. */
	return ratectl_legacy_units[rate->legacy_index];
}

/* Says whether two rates differ only by their key (see ratectl_order_key). */
static int
ratectl_same_group(
	const struct intel_wifi_rate *first,
	const struct intel_wifi_rate *second)
{
	int first_legacy;
	int second_legacy;

	/* Tells the legacy rates, which form one group, from the HT and VHT rates. */
	first_legacy = 1;
	if (first->kind == INTEL_WIFI_RATE_HT || first->kind == INTEL_WIFI_RATE_VHT)
		first_legacy = 0;
	second_legacy = 1;
	if (second->kind == INTEL_WIFI_RATE_HT || second->kind == INTEL_WIFI_RATE_VHT)
		second_legacy = 0;

	/* Puts two legacy rates in one group and a legacy and a high rate in none. */
	if (first_legacy != 0 && second_legacy != 0)
		return 1;
	if (first_legacy != 0 || second_legacy != 0)
		return 0;

	/* Puts two HT or VHT rates in one group when everything but the MCS agrees. */
	if (first->kind != second->kind ||
	    first->nss != second->nss ||
	    first->width != second->width ||
	    first->guard_ns != second->guard_ns) {
		return 0;
	}

	/* Reports that the two rates share a group. */
	return 1;
}

/* Reports how many chains a chain mask holds. */
static unsigned
ratectl_chain_count(
	uint8_t chains)
{
	unsigned count;

	/* Counts the chains of bits 0 and 1. */
	count = 0U;
	if ((chains & 0x01U) != 0U)
		count++;
	if ((chains & 0x02U) != 0U)
		count++;

	/* Reports the number of chains. */
	return count;
}

/* Adds one rate to the end of the candidate list; keeps the list as it was if the rate cannot be used. */
static void
ratectl_candidate_append(
	struct intel_wifi_ratectl *ratectl,
	const struct intel_wifi_rate *rate,
	unsigned *total)
{
	struct intel_wifi_ratectl_candidate *candidate;
	uint32_t word;
	uint32_t airtime;
	int result;

	/* Leaves the list alone when it is full. */
	if (*total >= INTEL_WIFI_RATECTL_CANDIDATES_MAX)
		return;

	/* Leaves out a rate the older rate format cannot carry. */
	result = drv_intel_wifi_ratetable_rate_encode(rate, &word);
	if (result != INTEL_WIFI_RATETABLE_OK)
		return;

	/* Leaves out a rate the air time formulas do not cover. */
	airtime = drv_intel_wifi_ratectl_airtime_ns(rate, INTEL_WIFI_RATECTL_REFERENCE_MPDU_BYTES);
	if (airtime == 0U)
		return;

	/* Fills the next candidate: nothing is known of the rate yet. */
	candidate = &ratectl->candidate[*total];
	kern_memset(candidate, 0, sizeof(*candidate));
	candidate->rate = *rate;
	candidate->rate_word = word;
	candidate->airtime_ns = airtime;

	/* Counts the candidate. */
	*total += 1U;
}

/* Builds the candidates of one width and stream count: both guard intervals and every MCS. */
static void
ratectl_candidates_build_group(
	struct intel_wifi_ratectl *ratectl,
	const struct wlan_link_capabilities *link,
	unsigned width,
	unsigned streams,
	unsigned *total)
{
	struct intel_wifi_rate rate;
	uint32_t short_guard_flag;
	unsigned guard;
	unsigned mcs;
	unsigned mcs_max;
	unsigned code;

	/* Takes the flag that says the link may use the short guard interval at this width. */
	short_guard_flag = WLAN_LINK_SGI_20;
	if (width == WLAN_LINK_WIDTH_40)
		short_guard_flag = WLAN_LINK_SGI_40;
	if (width == WLAN_LINK_WIDTH_80)
		short_guard_flag = WLAN_LINK_SGI_80;

	/* Takes the largest MCS the link allows for this stream count. */
	mcs_max = RATECTL_HT_MCS_MAX;
	if (link->mode == WLAN_LINK_VHT) {
		code = (unsigned)(link->vht_tx_mcs_map >> (2U * (streams - 1U))) & 0x03U;

		/* Code 3 says the stream count is not supported at all. */
		if (code == 3U)
			return;

		/* Codes 0, 1 and 2 allow MCS up to 7, 8 and 9. */
		mcs_max = RATECTL_HT_MCS_MAX + code;
	}

	/* Builds the long guard interval first and the short one where the link allows it. */
	for (guard = 0U;
	     guard < 2U;
	     guard++) {
		/* Stops after the long guard interval when the link may not use the short one at this width. */
		if (guard == 1U && (link->flags & short_guard_flag) == 0U)
			break;

		/* Builds one candidate per MCS the link allows. */
		for (mcs = 0U;
		     mcs <= mcs_max;
		     mcs++) {
			/* Skips an HT MCS the access point's receive mask lacks. */
			if (link->mode == WLAN_LINK_HT &&
			    (((unsigned)link->ht_tx_mcs[streams - 1U] >> mcs) & 0x01U) == 0U) {
				continue;
			}

			/* Skips VHT MCS 9 at 20 MHz, which one and two streams do not have. */
			if (link->mode == WLAN_LINK_VHT && width == WLAN_LINK_WIDTH_20 && mcs == 9U)
				continue;

			/* Describes the rate; the antennas are A for one stream and A and B for two. */
			kern_memset(&rate, 0, sizeof(rate));
			rate.kind = INTEL_WIFI_RATE_HT;
			if (link->mode == WLAN_LINK_VHT)
				rate.kind = INTEL_WIFI_RATE_VHT;
			rate.mcs = (uint8_t)mcs;
			rate.nss = (uint8_t)streams;
			rate.width = (uint8_t)width;
			rate.antennas = INTEL_WIFI_RATE_ANTENNA_A;
			if (streams == 2U)
				rate.antennas = INTEL_WIFI_RATE_ANTENNA_A | INTEL_WIFI_RATE_ANTENNA_B;
			if ((link->flags & WLAN_LINK_LDPC) != 0U)
				rate.ldpc = 1U;
			rate.guard_ns = 800U;
			if (guard == 1U)
				rate.guard_ns = 400U;

			/* Adds the rate to the list. */
			ratectl_candidate_append(ratectl, &rate, total);
		}
	}
}

/* Builds the HT or VHT candidates of the widths up to a limit. */
static void
ratectl_candidates_build_high(
	struct intel_wifi_ratectl *ratectl,
	const struct wlan_link_capabilities *link,
	unsigned width_last,
	unsigned *total)
{
	unsigned streams_max;
	unsigned chain_count;
	unsigned width;
	unsigned streams;

	/* Allows as many streams as the link, the chains and this module's table have. */
	streams_max = link->tx_nss;
	chain_count = ratectl_chain_count(ratectl->chains);
	if (streams_max > chain_count)
		streams_max = chain_count;
	if (streams_max > RATECTL_STREAMS_MAX)
		streams_max = RATECTL_STREAMS_MAX;

	/* Builds the narrow widths first, so a wider width only extends the list. */
	for (width = 0U;
	     width <= width_last;
	     width++) {
		for (streams = 1U;
		     streams <= streams_max;
		     streams++) {
			ratectl_candidates_build_group(ratectl, link, width, streams, total);
		}
	}
}

/* Builds the legacy candidates of the link. */
static void
ratectl_candidates_build_legacy(
	struct intel_wifi_ratectl *ratectl,
	const struct wlan_link_capabilities *link,
	unsigned *total)
{
	struct intel_wifi_rate rate;
	unsigned legacy_index;
	unsigned first;

	/* Starts at the OFDM rates on 5 GHz and at the CCK rates on 2.4 GHz. */
	first = INTEL_WIFI_RATE_LEGACY_FIRST_OFDM;
	if (ratectl->band == WLAN_BAND_2GHZ)
		first = 0U;

	/* Adds every rate the access point lists, slowest index first. */
	for (legacy_index = first;
	     legacy_index < INTEL_WIFI_RATE_LEGACY_COUNT;
	     legacy_index++) {
		/* Takes the rate when the access point lists it. */
		if (((unsigned)link->legacy_rates >> legacy_index) & 0x01U) {
			kern_memset(&rate, 0, sizeof(rate));
			rate.kind = INTEL_WIFI_RATE_OFDM;
			if (legacy_index < INTEL_WIFI_RATE_LEGACY_FIRST_OFDM)
				rate.kind = INTEL_WIFI_RATE_CCK;
			rate.legacy_index = (uint8_t)legacy_index;
			rate.antennas = INTEL_WIFI_RATE_ANTENNA_A;
			rate.guard_ns = 800U;
			ratectl_candidate_append(ratectl, &rate, total);
		}
	}
}

/* Finds the candidate with exactly these HT or VHT fields among the active ones. */
static unsigned
ratectl_find(
	const struct intel_wifi_ratectl *ratectl,
	uint8_t kind,
	uint8_t streams,
	uint8_t width,
	uint16_t guard_ns,
	uint8_t mcs)
{
	const struct intel_wifi_rate *rate;
	unsigned index;

	/* Looks for the candidate that matches in every field. */
	for (index = 0U;
	     index < ratectl->candidate_count;
	     index++) {
		rate = &ratectl->candidate[index].rate;
		if (rate->kind == kind &&
		    rate->nss == streams &&
		    rate->width == width &&
		    rate->guard_ns == guard_ns &&
		    rate->mcs == mcs) {
			return index;
		}
	}

	/* Reports that no candidate matches. */
	return INTEL_WIFI_RATECTL_NONE;
}

/* Finds the legacy candidate of a kind and index. */
static unsigned
ratectl_find_legacy(
	const struct intel_wifi_ratectl *ratectl,
	uint8_t kind,
	uint8_t legacy_index)
{
	const struct intel_wifi_rate *rate;
	unsigned index;

	/* Looks for the candidate that is this legacy rate. */
	for (index = 0U;
	     index < ratectl->candidate_count;
	     index++) {
		rate = &ratectl->candidate[index].rate;
		if (rate->kind == kind && rate->legacy_index == legacy_index)
			return index;
	}

	/* Reports that the link has no such legacy rate. */
	return INTEL_WIFI_RATECTL_NONE;
}

/* Finds the nearest candidate above or below one in speed, within its group. */
static unsigned
ratectl_adjacent(
	const struct intel_wifi_ratectl *ratectl,
	unsigned index,
	int upward)
{
	const struct intel_wifi_rate *base;
	const struct intel_wifi_rate *other;
	unsigned base_key;
	unsigned other_key;
	unsigned found_key;
	unsigned found;
	unsigned scan;
	int same;

	/* Takes the key of the rate whose neighbour is wanted. */
	base = &ratectl->candidate[index].rate;
	base_key = ratectl_order_key(base);

	/* Looks through the group for the key nearest on the wanted side. */
	found = INTEL_WIFI_RATECTL_NONE;
	found_key = 0U;
	for (scan = 0U;
	     scan < ratectl->candidate_count;
	     scan++) {
		other = &ratectl->candidate[scan].rate;
		same = ratectl_same_group(base, other);

		/* Skips the rate itself and the rates of another group. */
		if (scan == index || same == 0)
			continue;

		/* Keeps the nearest key on the wanted side. */
		other_key = ratectl_order_key(other);
		if (upward != 0 && other_key > base_key) {
			if (found == INTEL_WIFI_RATECTL_NONE || other_key < found_key) {
				found = scan;
				found_key = other_key;
			}
		} else if (upward == 0 && other_key < base_key) {
			if (found == INTEL_WIFI_RATECTL_NONE || other_key > found_key) {
				found = scan;
				found_key = other_key;
			}
		}
	}

	/* Reports the neighbour, or that the rate is the last one on that side. */
	return found;
}

/* Finds the candidate that differs from one by one more stream, the next width or the short guard interval. */
static unsigned
ratectl_neighbour_find(
	const struct intel_wifi_ratectl *ratectl,
	unsigned index,
	unsigned way)
{
	const struct intel_wifi_rate *base;
	unsigned found;

	/* Takes the rate whose neighbour is wanted. */
	base = &ratectl->candidate[index].rate;
	found = INTEL_WIFI_RATECTL_NONE;

	/* Finds the neighbour of the wanted kind; a legacy rate has only the next speed. */
	switch (way) {
	case RATECTL_NEIGHBOUR_MCS:
		found = ratectl_adjacent(ratectl, index, 1);
		break;
	case RATECTL_NEIGHBOUR_STREAMS:
		if (base->kind == INTEL_WIFI_RATE_HT || base->kind == INTEL_WIFI_RATE_VHT)
			found = ratectl_find(ratectl, base->kind, (uint8_t)(base->nss + 1U), base->width, base->guard_ns, base->mcs);
		break;
	case RATECTL_NEIGHBOUR_WIDTH:
		if (base->kind == INTEL_WIFI_RATE_HT || base->kind == INTEL_WIFI_RATE_VHT)
			found = ratectl_find(ratectl, base->kind, base->nss, (uint8_t)(base->width + 1U), base->guard_ns, base->mcs);
		break;
	case RATECTL_NEIGHBOUR_GUARD:
		if ((base->kind == INTEL_WIFI_RATE_HT || base->kind == INTEL_WIFI_RATE_VHT) && base->guard_ns == 800U)
			found = ratectl_find(ratectl, base->kind, base->nss, base->width, 400U, base->mcs);
		break;
	default:
		break;
	}

	/* Reports the neighbour, or that there is none. */
	return found;
}

/* Finds the slowest candidate. */
static unsigned
ratectl_slowest(
	const struct intel_wifi_ratectl *ratectl)
{
	unsigned index;
	unsigned slowest;

	/* Takes the candidate with the longest air time. */
	slowest = 0U;
	for (index = 1U;
	     index < ratectl->candidate_count;
	     index++) {
		if (ratectl->candidate[index].airtime_ns > ratectl->candidate[slowest].airtime_ns)
			slowest = index;
	}

	/* Reports the slowest candidate. */
	return slowest;
}

/*
 * Chooses the best, second best and most reliable rates of a legacy link.
 *
 * A legacy link starts at OFDM 24 Mbit/s, or at the fastest rate below it
 * when the access point lacks that one, then the rate below that and its
 * slowest rate.
 */
static void
ratectl_initial_choice_legacy(
	struct intel_wifi_ratectl *ratectl)
{
	unsigned best;
	unsigned second;
	unsigned reliable;
	unsigned scan;
	unsigned key;
	unsigned best_key;
	unsigned limit_key;

	/* Looks for OFDM 24 Mbit/s, the rate a connection starts near. */
	best = ratectl_find_legacy(ratectl, INTEL_WIFI_RATE_OFDM, 8U);

	/* Without it, takes the fastest rate that is not above 24 Mbit/s. */
	limit_key = ratectl_legacy_units[8];
	best_key = 0U;
	if (best == INTEL_WIFI_RATECTL_NONE) {
		for (scan = 0U;
		     scan < ratectl->candidate_count;
		     scan++) {
			key = ratectl_order_key(&ratectl->candidate[scan].rate);

			/* Skips a rate above 24 Mbit/s. */
			if (key > limit_key)
				continue;

			/* Keeps the fastest of the others. */
			if (key > best_key) {
				best_key = key;
				best = scan;
			}
		}
	}

	/* Falls back to the slowest rate when every rate is above 24 Mbit/s. */
	if (best == INTEL_WIFI_RATECTL_NONE)
		best = ratectl_slowest(ratectl);

	/* Takes the rate below the best as the second best, or the best itself when there is none. */
	second = ratectl_adjacent(ratectl, best, 0);
	if (second == INTEL_WIFI_RATECTL_NONE)
		second = best;

	/* Takes the slowest rate as the most reliable. */
	reliable = ratectl_slowest(ratectl);

	/* Publishes the choice. */
	ratectl->best = (uint16_t)best;
	ratectl->second = (uint16_t)second;
	ratectl->reliable = (uint16_t)reliable;
}

/*
 * Chooses the best, second best and most reliable rates of an HT or VHT
 * link.
 *
 * It starts at one stream, 20 MHz and the long guard interval, at MCS 3 (the
 * MCS nearest 24 Mbit/s), MCS 2 and MCS 0; a link whose access point lacks
 * those starts at its highest such MCS and the rate below it.
 */
static void
ratectl_initial_choice_high(
	struct intel_wifi_ratectl *ratectl)
{
	unsigned best;
	unsigned second;
	unsigned reliable;
	unsigned mcs;
	uint8_t kind;

	/* Starts at one stream, 20 MHz, the long guard interval and MCS 3. */
	kind = INTEL_WIFI_RATE_HT;
	if (ratectl->mode == WLAN_LINK_VHT)
		kind = INTEL_WIFI_RATE_VHT;
	best = ratectl_find(ratectl, kind, 1U, 0U, 800U, 3U);

	/* Takes the highest MCS of that group when MCS 3 is missing. */
	mcs = RATECTL_VHT_MCS_MAX + 1U;
	while (best == INTEL_WIFI_RATECTL_NONE && mcs > 0U) {
		mcs--;
		best = ratectl_find(ratectl, kind, 1U, 0U, 800U, (uint8_t)mcs);
	}

	/* Takes the slowest candidate for all three when the link has no such group at all. */
	if (best == INTEL_WIFI_RATECTL_NONE) {
		best = ratectl_slowest(ratectl);
		second = best;
		reliable = best;
	} else {
		/* Takes the MCS below the best, or the rate just below it when that MCS is missing, or the best itself. */
		second = INTEL_WIFI_RATECTL_NONE;
		if (ratectl->candidate[best].rate.mcs > 0U)
			second = ratectl_find(ratectl, kind, 1U, 0U, 800U, (uint8_t)(ratectl->candidate[best].rate.mcs - 1U));
		if (second == INTEL_WIFI_RATECTL_NONE)
			second = ratectl_adjacent(ratectl, best, 0);
		if (second == INTEL_WIFI_RATECTL_NONE)
			second = best;

		/* Takes MCS 0 as the most reliable rate, or the best when MCS 0 is missing. */
		reliable = ratectl_find(ratectl, kind, 1U, 0U, 800U, 0U);
		if (reliable == INTEL_WIFI_RATECTL_NONE)
			reliable = best;
	}

	/* Publishes the choice. */
	ratectl->best = (uint16_t)best;
	ratectl->second = (uint16_t)second;
	ratectl->reliable = (uint16_t)reliable;
}

/* Chooses the best, second best and most reliable rates a new connection starts with. */
static void
ratectl_initial_choice(
	struct intel_wifi_ratectl *ratectl)
{
	/* A legacy link and an HT or VHT link start at different rates. */
	if (ratectl->mode == WLAN_LINK_LEGACY)
		ratectl_initial_choice_legacy(ratectl);
	else
		ratectl_initial_choice_high(ratectl);
}

/*
 * Computes a candidate's expected throughput in kbit/s from its success
 * probability.
 *
 * The probability counts as nothing below 10 percent and as 90 percent
 * above that.  The time per frame is the rate's air time plus the fixed time
 * of a transmission shared by the average aggregate.  With the probability
 * in parts per million, 12000 bits and the time in nanoseconds the quotient
 * is kbit/s.  The product (at most 900000 * 12000) and the time (an air
 * time under a second plus at most 150 us) stay inside 64 bits.
 *
 * Values referenced: Linux 7.2 net/mac80211/rc80211_minstrel_ht.c
 * (minstrel_ht_get_tp_avg: no throughput below 10 percent, probability
 * capped at 90 percent).  Procedure referenced: the same function (the
 * throughput is the bounded probability over the air time plus the
 * overhead shared by the average aggregate length).
 */
static uint32_t
ratectl_throughput(
	const struct intel_wifi_ratectl *ratectl,
	const struct intel_wifi_ratectl_candidate *candidate)
{
	uint64_t probability;
	uint64_t frames_x256;
	uint64_t duration;

	/* Counts a rate that fails nine times in ten as worth nothing. */
	if (candidate->success_ppm < INTEL_WIFI_RATECTL_PROBABILITY_FLOOR_PPM)
		return 0U;

	/* Bounds the probability from above. */
	probability = candidate->success_ppm;
	if (probability > INTEL_WIFI_RATECTL_PROBABILITY_CAP_PPM)
		probability = INTEL_WIFI_RATECTL_PROBABILITY_CAP_PPM;

	/* Takes the average aggregate length, at least one frame. */
	frames_x256 = ratectl->aggregate_frames_x256;
	if (frames_x256 < 256U)
		frames_x256 = 256U;

	/* Adds the share of the fixed time one frame carries to its air time. */
	duration = (uint64_t)candidate->airtime_ns + (uint64_t)RATECTL_FIXED_TIME_NS * 256U / frames_x256;

	/* Reports the throughput in kbit/s of the reference MPDU's bits. */
	return (uint32_t)(probability * (INTEL_WIFI_RATECTL_REFERENCE_MPDU_BYTES * 8U) / duration);
}

/* Adds attempts and successes to a candidate's interval counters. */
static void
ratectl_count(
	struct intel_wifi_ratectl_candidate *candidate,
	uint32_t attempts,
	uint32_t successes)
{
	uint32_t room;

	/* Counts nothing more once the interval is full. */
	if (candidate->interval_attempts >= RATECTL_COUNT_MAX)
		return;

	/* Trims the attempts to what room is left, and the successes to the attempts. */
	room = RATECTL_COUNT_MAX - candidate->interval_attempts;
	if (attempts > room)
		attempts = room;
	if (successes > attempts)
		successes = attempts;

	/* Adds the counts; the successes never exceed the attempts. */
	candidate->interval_attempts += attempts;
	candidate->interval_successes += successes;
}

/* Says whether any active candidate has an attempt in the current interval. */
static int
ratectl_has_traffic(
	const struct intel_wifi_ratectl *ratectl)
{
	unsigned index;

	/* Looks for a candidate that was tried since the interval began. */
	for (index = 0U;
	     index < ratectl->candidate_count;
	     index++) {
		if (ratectl->candidate[index].interval_attempts != 0U)
			return 1;
	}

	/* Reports that nothing was sent. */
	return 0;
}

/*
 * Folds the finished interval into the statistics; reports whether any
 * candidate was counted.
 *
 * A candidate that was tried takes the interval's success probability as
 * its first measurement, and afterwards keeps three quarters of its old
 * value.  One that was not tried is left as it was.  The successes are
 * scaled by one million before the division, which fits 64 bits because the
 * counts stop at about 16 million.
 *
 * Procedure referenced: Linux 7.2 net/mac80211/rc80211_minstrel_ht.c
 * (minstrel_ht_update_stats: statistics of the interval update the
 * averages, and only rates tried in it).
 */
static int
ratectl_interval_close(
	struct intel_wifi_ratectl *ratectl)
{
	struct intel_wifi_ratectl_candidate *candidate;
	uint64_t probability;
	uint64_t blended;
	unsigned index;
	int counted;

	/* Updates every candidate that was tried in the interval. */
	counted = 0;
	for (index = 0U;
	     index < ratectl->candidate_count;
	     index++) {
		candidate = &ratectl->candidate[index];

		/* Leaves a candidate that was not tried as it was. */
		if (candidate->interval_attempts == 0U)
			continue;

		/* Takes the interval's success probability in parts per million. */
		probability = (uint64_t)candidate->interval_successes * 1000000U / candidate->interval_attempts;

		/* Takes it as it is the first time, and blends it with the old value afterwards. */
		if (candidate->measured == 0U) {
			candidate->success_ppm = (uint32_t)probability;
		} else {
			blended = (uint64_t)INTEL_WIFI_RATECTL_PROBABILITY_OLD_WEIGHT * candidate->success_ppm;
			blended += probability * (INTEL_WIFI_RATECTL_PROBABILITY_WEIGHT_DIVISOR - INTEL_WIFI_RATECTL_PROBABILITY_OLD_WEIGHT);
			candidate->success_ppm = (uint32_t)(blended / INTEL_WIFI_RATECTL_PROBABILITY_WEIGHT_DIVISOR);
		}
		candidate->measured = 1U;

		/* Recomputes the throughput the new probability predicts and empties the interval's counts. */
		candidate->throughput_kbps = ratectl_throughput(ratectl, candidate);
		candidate->interval_attempts = 0U;
		candidate->interval_successes = 0U;
		counted = 1;
	}

	/* Reports whether the interval counted anything. */
	return counted;
}

/*
 * Picks the best, second best and most reliable rates from the statistics.
 *
 * The best is the measured rate with the highest throughput (the shorter
 * air time wins a tie).  The second best is the next one that sends no more
 * streams than the best, because the firmware's table puts the steps of two
 * streams before those of one; without one, the rate just below the best.
 * The most reliable is the single-stream rate with the highest success
 * probability.  When no measured rate has any throughput the best is the
 * most reliable one.  A change of any of the three asks for a new table.
 *
 * Procedure referenced: Linux 7.2 net/mac80211/rc80211_minstrel_ht.c
 * (minstrel_ht_update_stats: the highest throughput, the most reliable rate
 * among single-stream rates).
 */
static void
ratectl_select(
	struct intel_wifi_ratectl *ratectl)
{
	const struct intel_wifi_ratectl_candidate *current;
	const struct intel_wifi_ratectl_candidate *chosen;
	unsigned best;
	unsigned second;
	unsigned reliable;
	unsigned best_streams;
	unsigned streams;
	unsigned index;

	/* Finds the single-stream rate that succeeds most often, a faster one winning a tie. */
	reliable = INTEL_WIFI_RATECTL_NONE;
	for (index = 0U;
	     index < ratectl->candidate_count;
	     index++) {
		current = &ratectl->candidate[index];
		streams = ratectl_streams(&current->rate);

		/* Skips a rate that was never measured and a rate of more than one stream. */
		if (current->measured == 0U || streams != 1U)
			continue;

		/* Takes the first rate left as the one to beat. */
		if (reliable == INTEL_WIFI_RATECTL_NONE) {
			reliable = index;
			continue;
		}

		/* Prefers the higher success probability, then the higher throughput. */
		chosen = &ratectl->candidate[reliable];
		if (current->success_ppm > chosen->success_ppm) {
			reliable = index;
		} else if (current->success_ppm == chosen->success_ppm &&
			   current->throughput_kbps > chosen->throughput_kbps) {
			reliable = index;
		}
	}

	/* Keeps the old most reliable rate when no single-stream rate was measured. */
	if (reliable == INTEL_WIFI_RATECTL_NONE)
		reliable = ratectl->reliable;

	/* Finds the measured rate with the highest throughput, a shorter air time winning a tie. */
	best = INTEL_WIFI_RATECTL_NONE;
	for (index = 0U;
	     index < ratectl->candidate_count;
	     index++) {
		current = &ratectl->candidate[index];

		/* Skips a rate that was never measured. */
		if (current->measured == 0U)
			continue;

		/* Takes the first rate left as the one to beat. */
		if (best == INTEL_WIFI_RATECTL_NONE) {
			best = index;
			continue;
		}

		/* Prefers the higher throughput, then the shorter air time. */
		chosen = &ratectl->candidate[best];
		if (current->throughput_kbps > chosen->throughput_kbps) {
			best = index;
		} else if (current->throughput_kbps == chosen->throughput_kbps &&
			   current->airtime_ns < chosen->airtime_ns) {
			best = index;
		}
	}

	/*
	 * Falls back to the most reliable rate when nothing measured has any
	 * throughput; otherwise the second best is the next rate by throughput.
	 */
	if (best == INTEL_WIFI_RATECTL_NONE || ratectl->candidate[best].throughput_kbps == 0U) {
		best = reliable;
		second = ratectl_adjacent(ratectl, best, 0);
		if (second == INTEL_WIFI_RATECTL_NONE)
			second = best;
	} else {
		/* Finds the next best rate that sends no more streams than the best. */
		best_streams = ratectl_streams(&ratectl->candidate[best].rate);
		second = INTEL_WIFI_RATECTL_NONE;
		for (index = 0U;
		     index < ratectl->candidate_count;
		     index++) {
			current = &ratectl->candidate[index];
			streams = ratectl_streams(&current->rate);

			/* Skips the best itself, a rate without a measurement or a throughput, and a rate of more streams than the best. */
			if (index == best ||
			    current->measured == 0U ||
			    current->throughput_kbps == 0U ||
			    streams > best_streams) {
				continue;
			}

			/* Takes the first rate left as the one to beat. */
			if (second == INTEL_WIFI_RATECTL_NONE) {
				second = index;
				continue;
			}

			/* Prefers the higher throughput, then the shorter air time. */
			chosen = &ratectl->candidate[second];
			if (current->throughput_kbps > chosen->throughput_kbps) {
				second = index;
			} else if (current->throughput_kbps == chosen->throughput_kbps &&
				   current->airtime_ns < chosen->airtime_ns) {
				second = index;
			}
		}

		/* Falls back to the rate just below the best, then to the best itself. */
		if (second == INTEL_WIFI_RATECTL_NONE)
			second = ratectl_adjacent(ratectl, best, 0);
		if (second == INTEL_WIFI_RATECTL_NONE)
			second = best;
	}

	/* Asks for a new table when any of the three changed. */
	if (best != ratectl->best || second != ratectl->second || reliable != ratectl->reliable)
		ratectl->table_changed = 1U;

	/* Publishes the choice. */
	ratectl->best = (uint16_t)best;
	ratectl->second = (uint16_t)second;
	ratectl->reliable = (uint16_t)reliable;
}

/*
 * Picks the candidate the next sampling window tries, or the index that
 * names none.
 *
 * It tries, in turn, the neighbours of the best rate (the next MCS, one more
 * stream, the next width, the short guard interval) and takes the first one
 * that is faster than the best and has no measurement and no count yet.  When
 * none is left it takes the candidate sampled longest ago (the faster one on
 * a tie) among those that send at least as many streams as the best, because
 * the table puts steps of more streams first.  A link whose only candidate is
 * the best has nothing to try.
 *
 * Procedure referenced: Linux 7.2 net/mac80211/rc80211_minstrel_ht.c
 * (__minstrel_ht_get_sample_rate: sampling prefers rates that are faster
 * than the best and not measured yet).
 */
static unsigned
ratectl_sample_pick(
	const struct intel_wifi_ratectl *ratectl)
{
	const struct intel_wifi_ratectl_candidate *current;
	const struct intel_wifi_ratectl_candidate *chosen;
	unsigned way;
	unsigned found;
	unsigned index;
	unsigned best_streams;
	unsigned streams;

	/* Tries the neighbours of the best rate in order. */
	for (way = 0U;
	     way < RATECTL_NEIGHBOUR_COUNT;
	     way++) {
		found = ratectl_neighbour_find(ratectl, ratectl->best, way);

		/* Skips a way the best rate has no neighbour in. */
		if (found == INTEL_WIFI_RATECTL_NONE)
			continue;

		/* Takes a neighbour that is faster and has no data at all. */
		current = &ratectl->candidate[found];
		if (current->measured == 0U &&
		    current->interval_attempts == 0U &&
		    current->airtime_ns < ratectl->candidate[ratectl->best].airtime_ns) {
			return found;
		}
	}

	/* Takes the candidate sampled longest ago among those whose streams keep the table's order. */
	best_streams = ratectl_streams(&ratectl->candidate[ratectl->best].rate);
	found = INTEL_WIFI_RATECTL_NONE;
	for (index = 0U;
	     index < ratectl->candidate_count;
	     index++) {
		current = &ratectl->candidate[index];
		streams = ratectl_streams(&current->rate);

		/* Skips the best itself and the rates of fewer streams. */
		if (index == ratectl->best || streams < best_streams)
			continue;

		/* Takes the first rate left as the one to beat. */
		if (found == INTEL_WIFI_RATECTL_NONE) {
			found = index;
			continue;
		}

		/* Prefers the rate sampled longest ago, then the faster one. */
		chosen = &ratectl->candidate[found];
		if (current->last_sampled_ms < chosen->last_sampled_ms) {
			found = index;
		} else if (current->last_sampled_ms == chosen->last_sampled_ms &&
			   current->airtime_ns < chosen->airtime_ns) {
			found = index;
		}
	}

	/* Reports the candidate to try, or that there is none. */
	return found;
}

/*
 * Works out the rate and the candidate of every step of the current table.
 *
 * Three steps of the first rate, three of the second, four of the most
 * reliable one and the fallback steps of legacy rates.  While a rate is
 * being sampled it takes the first steps and the best rate takes the place
 * of the second.  A step whose rate is not a candidate (a legacy rate on a
 * link of a higher mode) has the index that names none.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/rs.c
 * (iwl_mvm_rs_tx_status: a transmit response is counted by walking the rate
 * table, one step per retry).
 */
static void
ratectl_steps_resolve(
	const struct intel_wifi_ratectl *ratectl,
	struct intel_wifi_rate *rate,
	unsigned *index)
{
	const struct ratectl_fallback *fallback;
	unsigned head;
	unsigned next;
	unsigned source;
	unsigned position;
	unsigned step;

	/* Takes the rates of the first and second group of steps. */
	head = ratectl->best;
	next = ratectl->second;
	if (ratectl->state == INTEL_WIFI_RATECTL_SAMPLE && ratectl->sampling < ratectl->candidate_count) {
		head = ratectl->sampling;
		next = ratectl->best;
	}

	/*
	 * Fills every step of the table.  The steps from RATECTL_FALLBACK_START
	 * on are legacy rates, tried in order of falling speed; the steps before
	 * them are one of the three chosen rates.
	 */
	for (step = 0U;
	     step < INTEL_WIFI_RATETABLE_STEPS;
	     step++) {
		if (step >= RATECTL_FALLBACK_START) {
			position = step - RATECTL_FALLBACK_START;
			if (ratectl->band == WLAN_BAND_5GHZ)
				fallback = &ratectl_fallback_5ghz[position / INTEL_WIFI_RATECTL_RETRIES_PER_STEP];
			else
				fallback = &ratectl_fallback_2ghz[position];

			kern_memset(&rate[step], 0, sizeof(rate[step]));
			rate[step].kind = fallback->kind;
			rate[step].legacy_index = fallback->legacy_index;
			rate[step].antennas = INTEL_WIFI_RATE_ANTENNA_A;
			rate[step].guard_ns = 800U;
			index[step] = ratectl_find_legacy(ratectl, fallback->kind, fallback->legacy_index);
		} else {
			if (step < RATECTL_SECOND_START)
				source = head;
			else if (step < RATECTL_RELIABLE_START)
				source = next;
			else
				source = ratectl->reliable;

			rate[step] = ratectl->candidate[source].rate;
			index[step] = source;
		}
	}
}

/* Fills a table from the current rates and colour. */
static int
ratectl_table_fill(
	const struct intel_wifi_ratectl *ratectl,
	struct intel_wifi_ratetable *table)
{
	struct intel_wifi_rate rate[INTEL_WIFI_RATETABLE_STEPS];
	unsigned index[INTEL_WIFI_RATETABLE_STEPS];
	unsigned single_start;
	unsigned streams;
	unsigned step;
	int found_single;
	int result;

	/* Starts from an empty table, so every field not set below is 0. */
	kern_memset(table, 0, sizeof(*table));

	/* Works out the rate of every step. */
	ratectl_steps_resolve(ratectl, rate, index);

	/*
	 * Encodes every step, and finds the first step that does not send two
	 * streams.  The chosen rates keep the steps of two streams in front of
	 * those of one, so that step is the boundary the firmware needs.
	 */
	single_start = INTEL_WIFI_RATETABLE_STEPS;
	found_single = 0;
	for (step = 0U;
	     step < INTEL_WIFI_RATETABLE_STEPS;
	     step++) {
		result = drv_intel_wifi_ratetable_rate_encode(&rate[step], &table->rate[step]);
		if (result != INTEL_WIFI_RATETABLE_OK)
			return INTEL_WIFI_RATECTL_UNSUPPORTED;

		streams = ratectl_streams(&rate[step]);
		if (found_single == 0 && streams != RATECTL_STREAMS_MAX) {
			single_start = step;
			found_single = 1;
		}
	}

	/* Sets the aggregation limits and the colour, and leaves the station to the caller. */
	table->aggregate_time_limit = INTEL_WIFI_RATETABLE_AGGREGATE_TIME_DEFAULT;
	table->aggregate_retry_limit = INTEL_WIFI_RATETABLE_AGGREGATE_RETRY_LIMIT;
	table->aggregate_frame_limit = ratectl->aggregate_frame_limit;
	table->station = 0U;
	table->color = ratectl->color;
	table->use_rts = 0U;

	/* Sets the stream boundary and the antennas of the steps on each side of it. */
	table->single_stream_start = (uint8_t)single_start;
	table->single_antennas = INTEL_WIFI_RATE_ANTENNA_A;
	table->dual_antennas = INTEL_WIFI_RATE_ANTENNA_A | INTEL_WIFI_RATE_ANTENNA_B;

	/*
	 * Allows STBC on the single-stream steps when the link does; the
	 * allowance is the RATECTL_FLAG_STBC bit of the reserved byte, which
	 * init sets.
	 */
	if ((ratectl->reserved & RATECTL_FLAG_STBC) != 0U)
		table->single_stbc = 1U;

	/* Succeeded: the table holds the current rates. */
	return INTEL_WIFI_RATECTL_OK;
}
