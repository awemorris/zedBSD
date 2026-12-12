/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * BBR congestion control, version 3 (tcp-bbr.h).
 *
 * BBR models the path by two numbers it measures: the bandwidth, the
 * largest delivery rate of the last two bandwidth probing cycles, and the
 * least round trip of the last ten seconds.  Their product, the
 * bandwidth-delay product, is the data the path holds without a queue.
 * The connection is paced at a gain times the bandwidth, and its window
 * is a gain times the product.  The gains follow a state machine: Startup
 * doubles the rate each round until the bandwidth stops growing or losses
 * pass 2 %, Drain empties the queue Startup made, ProbeBW cycles between
 * sending a little below the bandwidth (DOWN, CRUISE) and probing above it
 * (REFILL, UP) every few seconds, and ProbeRTT lowers the data in flight
 * to half the product for 200 ms when the least round trip has not been
 * seen for ten seconds.  Losses bound the data in flight: over a round
 * that loses more than 2 % of it, the long-term bound becomes what was in
 * flight then; each round with a loss outside probing cuts the short-term
 * bounds to 0.7 of themselves.
 *
 * Gains and fractions are per mille.  Rates are bytes a second, so the
 * product of a rate and a time in microseconds is divided by a million;
 * every product is formed in 64 bits within the window's and the rate's
 * range (TCP_BBR_CWND_MAX, and rates below 2^40 bytes a second).
 *
 * Procedure referenced: the IETF's draft-ietf-ccwg-bbr-07 (BBR Congestion
 * Control, BBRv3), sections 4.1 and 5; the windowed maximum is Linux's
 * lib/win_minmax.c (Kathleen Nichols' algorithm), as the draft refers to.
 */

#include "tcp-bbr.h"

/* The unit of the gains and fractions: per mille. */
#define TCP_BBR_UNIT	1000U

/* A million: microseconds in a second, for a rate times a time. */
#define TCP_BBR_US_PER_S	1000000U

/* What the draft calls infinite: a bound not set, a round trip not measured. */
#define TCP_BBR_INFINITE	UINT32_MAX
#define TCP_BBR_INFINITE_BW	UINT64_MAX

/* The pacing gains of the states (the draft's section 5.6.1): Startup's 4 ln 2, Drain's 1/2, ProbeBW_DOWN's 0.9, 1 in CRUISE, REFILL and ProbeRTT, and ProbeBW_UP's 1.25. */
#define TCP_BBR_STARTUP_PACING_GAIN	2770U
#define TCP_BBR_DRAIN_PACING_GAIN	500U
#define TCP_BBR_DOWN_PACING_GAIN	900U
#define TCP_BBR_UNIT_PACING_GAIN	1000U
#define TCP_BBR_UP_PACING_GAIN		1250U

/* The window gains: 2 by default, 2.25 in ProbeBW_UP, 1/2 in ProbeRTT. */
#define TCP_BBR_DEFAULT_CWND_GAIN	2000U
#define TCP_BBR_UP_CWND_GAIN		2250U
#define TCP_BBR_PROBE_RTT_CWND_GAIN	500U

/* The rate is paced 1 % below the bandwidth (BBR.PacingMarginPercent). */
#define TCP_BBR_PACING_MARGIN	10U

/* The loss rate a round may have while probing (BBR.LossThresh, 2 %). */
#define TCP_BBR_LOSS_THRESH	20U

/* The cut of the short-term bounds a round with a loss makes, and the floor of the long-term one (BBR.Beta, 0.7). */
#define TCP_BBR_BETA	700U

/* The part of the long-term bound left free for other flows in CRUISE and ProbeRTT (BBR.Headroom, 0.15). */
#define TCP_BBR_HEADROOM	150U

/* The least window, in segments, that keeps the pipe full with every second segment acknowledged (BBR.MinPipeCwnd). */
#define TCP_BBR_MIN_PIPE_SEGMENTS	4U

/* Startup's full pipe: a round whose rate grows less than 1.25 times counts, three in a row fill it. */
#define TCP_BBR_FULL_BW_GROWTH	1250U
#define TCP_BBR_FULL_BW_COUNT	3U

/* The loss events in a round that end Startup with SACK (BBR.StartupFullLossCnt). */
#define TCP_BBR_STARTUP_FULL_LOSS_COUNT	6U

/* The rounds of Drain at most past the one it began in. */
#define TCP_BBR_DRAIN_ROUNDS_MAX	3U

/* The rounds the aggregation filter keeps after Startup (BBR.ExtraAckedFilterLen), and 1 in it. */
#define TCP_BBR_EXTRA_ACKED_ROUNDS	10U

/* How long the least round trip holds (BBR.MinRTTFilterLen, 10 s), and ProbeRTT's least length (BBR.ProbeRTTDuration, 200 ms). */
#define TCP_BBR_MIN_RTT_FILTER_US	10000000U
#define TCP_BBR_PROBE_RTT_US		200000U

/* The wait before a bandwidth probe: 2 s and a random part of up to 1 s. */
#define TCP_BBR_PROBE_WAIT_BASE_US	2000000U
#define TCP_BBR_PROBE_WAIT_RANDOM_US	1000000U

/* The most rounds a probe waits for Reno's sake (the draft's 63), and the cap on the doublings of ProbeBW_UP's growth. */
#define TCP_BBR_RENO_ROUNDS_MAX		63U
#define TCP_BBR_PROBE_UP_ROUNDS_MAX	30U

/* The send quantum: the data of a millisecond at the pacing rate, within two segments and 64 KB; three of them are the offload budget. */
#define TCP_BBR_QUANTUM_US	1000U
#define TCP_BBR_QUANTUM_MAX	65536U
#define TCP_BBR_QUANTUM_MIN_SEGMENTS	2U
#define TCP_BBR_OFFLOAD_QUANTA	3U

/* undo_state when no loss episode is to be undone (the draft's None). */
#define TCP_BBR_UNDO_NONE	7U

/* The round trip assumed for the first pacing rate before a sample, 1 ms. */
#define TCP_BBR_DEFAULT_RTT_US	1000U

static void tcp_bbr_filter_reset(struct tcp_bbr_max_filter *filter, uint32_t time, uint64_t value);
static uint64_t tcp_bbr_filter_update(struct tcp_bbr_max_filter *filter, uint32_t window, uint32_t time, uint64_t value);
static uint32_t tcp_bbr_clamp(uint64_t value);
static uint32_t tcp_bbr_min_pipe(const struct tcp_bbr *bbr);
static uint32_t tcp_bbr_quantum(const struct tcp_bbr *bbr);
static uint32_t tcp_bbr_bdp_multiple(struct tcp_bbr *bbr, uint64_t bw, unsigned gain);
static uint32_t tcp_bbr_quantization_budget(const struct tcp_bbr *bbr, uint32_t cap);
static uint32_t tcp_bbr_inflight(struct tcp_bbr *bbr, uint64_t bw, unsigned gain);
static uint32_t tcp_bbr_inflight_with_headroom(const struct tcp_bbr *bbr);
static uint32_t tcp_bbr_target_inflight(const struct tcp_bbr *bbr);
static int tcp_bbr_in_probe_bw(const struct tcp_bbr *bbr);
static int tcp_bbr_probing_bw(const struct tcp_bbr *bbr);
static int tcp_bbr_inflight_too_high(uint32_t lost, uint32_t tx_in_flight, int sack);
static void tcp_bbr_start_round(struct tcp_bbr *bbr);
static void tcp_bbr_reset_full_bw(struct tcp_bbr *bbr);
static void tcp_bbr_reset_short_term(struct tcp_bbr *bbr);
static void tcp_bbr_reset_congestion_signals(struct tcp_bbr *bbr);
static void tcp_bbr_save_cwnd(struct tcp_bbr *bbr, int in_recovery);
static void tcp_bbr_restore_cwnd(struct tcp_bbr *bbr);
static void tcp_bbr_save_state_upon_loss(struct tcp_bbr *bbr, int in_recovery);
static void tcp_bbr_enter_startup(struct tcp_bbr *bbr);
static void tcp_bbr_enter_drain(struct tcp_bbr *bbr);
static void tcp_bbr_pick_probe_wait(struct tcp_bbr *bbr, uint32_t random);
static void tcp_bbr_start_probe_bw_down(struct tcp_bbr *bbr, uint64_t now_us, uint32_t random);
static void tcp_bbr_start_probe_bw_cruise(struct tcp_bbr *bbr);
static void tcp_bbr_start_probe_bw_refill(struct tcp_bbr *bbr);
static void tcp_bbr_start_probe_bw_up(struct tcp_bbr *bbr, const struct tcp_bbr_sample *sample);
static void tcp_bbr_raise_longterm_slope(struct tcp_bbr *bbr);
static void tcp_bbr_probe_longterm_upward(struct tcp_bbr *bbr, const struct tcp_bbr_sample *sample);
static int tcp_bbr_adapt_long_term_model(struct tcp_bbr *bbr, const struct tcp_bbr_sample *sample);
static int tcp_bbr_time_to_probe_bw(struct tcp_bbr *bbr, uint64_t now_us);
static int tcp_bbr_time_to_cruise(struct tcp_bbr *bbr, const struct tcp_bbr_sample *sample);
static int tcp_bbr_time_to_go_down(struct tcp_bbr *bbr, const struct tcp_bbr_sample *sample);
static void tcp_bbr_update_probe_bw_cycle(struct tcp_bbr *bbr, const struct tcp_bbr_sample *sample, uint64_t now_us);
static void tcp_bbr_update_max_bw(struct tcp_bbr *bbr, const struct tcp_bbr_sample *sample);
static void tcp_bbr_update_congestion_signals(struct tcp_bbr *bbr, const struct tcp_bbr_sample *sample);
static void tcp_bbr_update_ack_aggregation(struct tcp_bbr *bbr, const struct tcp_bbr_sample *sample, uint64_t now_us);
static void tcp_bbr_check_full_bw(struct tcp_bbr *bbr, const struct tcp_bbr_sample *sample);
static void tcp_bbr_check_startup_done(struct tcp_bbr *bbr, const struct tcp_bbr_sample *sample);
static void tcp_bbr_check_drain_done(struct tcp_bbr *bbr, const struct tcp_bbr_sample *sample, uint64_t now_us);
static void tcp_bbr_update_min_rtt(struct tcp_bbr *bbr, const struct tcp_bbr_sample *sample, uint64_t now_us);
static uint32_t tcp_bbr_probe_rtt_cwnd(struct tcp_bbr *bbr);
static void tcp_bbr_exit_probe_rtt(struct tcp_bbr *bbr, uint64_t now_us);
static void tcp_bbr_check_probe_rtt_done(struct tcp_bbr *bbr, uint64_t now_us);
static void tcp_bbr_check_probe_rtt(struct tcp_bbr *bbr, const struct tcp_bbr_sample *sample, uint64_t now_us);
static void tcp_bbr_set_pacing_rate_with_gain(struct tcp_bbr *bbr, unsigned gain);
static void tcp_bbr_set_cwnd(struct tcp_bbr *bbr, const struct tcp_bbr_sample *sample);

/*
 * Starts a connection's BBR (the draft's OnInit): no bandwidth measured,
 * the round trip of the smoothed estimate if there is one, Startup, and a
 * pacing rate of Startup's gain times the initial window over the round
 * trip (1 ms before a sample).
 */
void
tcp_bbr_init(
	struct tcp_bbr *bbr,
	uint32_t cwnd,
	uint32_t srtt_us,
	uint64_t now_us)
{
	uint32_t rtt_us;
	uint64_t nominal;
	unsigned index;

	/* The window it starts from and the model's empty start. */
	bbr->cwnd = cwnd;
	bbr->initial_cwnd = cwnd;
	bbr->mark_app_limited = 0;
	bbr->delivered = 0;
	bbr->mss = 0;
	bbr->random = 0;
	bbr->max_bw = 0;
	bbr->bw = 0;
	bbr->bw_latest = 0;
	bbr->bdp = 0;
	bbr->max_inflight = 0;
	bbr->inflight_latest = 0;
	bbr->inflight_longterm = TCP_BBR_INFINITE;

	/* The two cycles' slots of the bandwidth filter, both empty. */
	for (index = 0; index < 2U; index++)
		bbr->max_bw_slot[index] = 0;

	/* The least round trip: the smoothed estimate's, or none yet. */
	bbr->min_rtt_us = TCP_BBR_INFINITE;
	if (srtt_us != 0)
		bbr->min_rtt_us = srtt_us;

	/* Stamps the round trip floor with now. */
	bbr->min_rtt_stamp_us = now_us;
	bbr->min_rtt_expired = 0;

	/* ProbeRTT, the saved window and the undo, none yet. */
	bbr->probe_rtt_done_stamp_us = 0;
	bbr->probe_rtt_round_done = 0;
	bbr->probe_rtt_cwnd = TCP_BBR_INFINITE;
	bbr->prior_cwnd = 0;
	bbr->undo_state = TCP_BBR_UNDO_NONE;
	bbr->undo_bw_shortterm = 0;
	bbr->undo_inflight_shortterm = 0;
	bbr->undo_inflight_longterm = 0;
	bbr->idle_restart = 0;

	/* The aggregation estimate. */
	tcp_bbr_filter_reset(&bbr->extra_acked_filter, 0, 0);
	bbr->extra_acked = 0;
	bbr->extra_acked_interval_start_us = now_us;
	bbr->extra_acked_delivered = 0;

	/* ProbeBW's cycle, not yet begun. */
	bbr->full_bw_reached = 0;
	bbr->probe_up_acked_per_inc = TCP_BBR_INFINITE;
	bbr->bw_probe_up_acked = 0;
	bbr->bw_probe_up_rounds = 0;
	bbr->rounds_since_probe_up = 0;
	bbr->check_probe_loss = 0;
	bbr->prev_probe_too_high = 0;
	bbr->prev_probe_precautionary = 0;
	bbr->is_bw_probe_stopping = 0;
	bbr->cycle_stamp_us = 0;
	bbr->bw_probe_wait_us = 0;
	bbr->drain_start_round = 0;

	/* The signals, the short-term model, the rounds and the full pipe estimator, each from its start. */
	tcp_bbr_reset_congestion_signals(bbr);
	tcp_bbr_reset_short_term(bbr);
	bbr->next_round_delivered = 0;
	bbr->round_start = 0;
	bbr->round_count = 0;
	bbr->loss_round_delivered = 0;
	bbr->loss_round_start = 0;
	tcp_bbr_reset_full_bw(bbr);

	/* The first pacing rate (InitPacingRate): Startup's gain times the initial window a round trip. */
	rtt_us = TCP_BBR_DEFAULT_RTT_US;
	if (srtt_us != 0)
		rtt_us = srtt_us;

	/* The nominal rate: the window over that round trip. */
	nominal = (uint64_t)cwnd * TCP_BBR_US_PER_S / rtt_us;
	bbr->pacing_rate = nominal * TCP_BBR_STARTUP_PACING_GAIN / TCP_BBR_UNIT;

	/* Startup. */
	tcp_bbr_enter_startup(bbr);
}

/*
 * Takes an acknowledgement into the model and the state machine, and sets
 * the pacing rate and the window from them (the draft's UpdateOnACK after
 * the rate sample: UpdateModelAndState and UpdateControlParameters).
 */
void
tcp_bbr_ack(
	struct tcp_bbr *bbr,
	const struct tcp_bbr_sample *sample,
	uint64_t now_us)
{
	/* The connection's own figures, as this acknowledgement left them. */
	bbr->delivered = sample->delivered_total;
	bbr->mss = sample->mss;
	bbr->cwnd = sample->cwnd;
	bbr->random = sample->random;
	bbr->mark_app_limited = 0;

	/* The latest delivery signals, and whether a loss round ended (UpdateLatestDeliverySignals). */
	bbr->loss_round_start = 0;
	if (sample->rate > bbr->bw_latest)
		bbr->bw_latest = sample->rate;

	/* The most the sample delivered is the inflight signal. */
	if (sample->delivered > bbr->inflight_latest)
		bbr->inflight_latest = tcp_bbr_clamp(sample->delivered);

	/* A sample sent after the previous round ended starts a new loss round. */
	if (sample->has_rate && sample->prior_delivered >= bbr->loss_round_delivered) {
		bbr->loss_round_delivered = sample->delivered_total;
		bbr->loss_round_start = 1;
	}

	/* The model and the state (UpdateModelAndState). */
	tcp_bbr_update_congestion_signals(bbr, sample);
	tcp_bbr_update_ack_aggregation(bbr, sample, now_us);
	tcp_bbr_check_full_bw(bbr, sample);
	tcp_bbr_check_startup_done(bbr, sample);
	tcp_bbr_check_drain_done(bbr, sample, now_us);
	tcp_bbr_update_probe_bw_cycle(bbr, sample, now_us);
	tcp_bbr_update_min_rtt(bbr, sample, now_us);
	tcp_bbr_check_probe_rtt(bbr, sample, now_us);

	/* The latest signals start again with a new loss round (AdvanceLatestDeliverySignals). */
	if (bbr->loss_round_start) {
		bbr->bw_latest = sample->rate;
		bbr->inflight_latest = tcp_bbr_clamp(sample->delivered);
		bbr->loss_events_in_round = 0;
	}

	/* The bandwidth the model uses, within the short-term bound (BoundBWForModel). */
	bbr->bw = bbr->max_bw;
	if (bbr->bw_shortterm < bbr->bw)
		bbr->bw = bbr->bw_shortterm;

	/* The control (UpdateControlParameters): the pacing rate, then the window. */
	tcp_bbr_set_pacing_rate_with_gain(bbr, bbr->pacing_gain);
	tcp_bbr_set_cwnd(bbr, sample);
}

/*
 * Takes a segment TCP has just marked lost (the draft's HandleLostPacket):
 * a loss in the round, and while a bandwidth probe's segments are judged,
 * a check of whether the loss rate since it went says the data in flight
 * was too high, whose long-term bound is then where losses crossed 2 %
 * (InflightAtLoss).  size is the segment's data, tx_in_flight what was in
 * flight when it went, lost_since_sent the data marked lost since then
 * (this segment's included).
 */
void
tcp_bbr_lost(
	struct tcp_bbr *bbr,
	uint32_t size,
	uint32_t tx_in_flight,
	uint32_t lost_since_sent,
	int app_limited,
	int sack,
	uint64_t delivered_total,
	int in_recovery,
	uint64_t now_us)
{
	int64_t inflight_prev;
	int64_t lost_prev;
	int64_t lost_prefix;
	int64_t at_loss;
	uint32_t target;
	uint32_t floor;
	int too_high;

	/* The first loss of a round saves the model for an undo (NoteLoss). */
	bbr->delivered = delivered_total;
	if (!bbr->is_loss_in_round) {
		bbr->loss_round_delivered = delivered_total;
		tcp_bbr_save_state_upon_loss(bbr, in_recovery);
	}

	/* The round now has a loss, and counts it. */
	bbr->is_loss_in_round = 1;
	bbr->loss_events_in_round++;

	/* Only a segment sent while probing the bandwidth is judged. */
	if (!bbr->check_probe_loss)
		return;

	/* Judges whether the loss rate is too high for this inflight. */
	too_high = tcp_bbr_inflight_too_high(lost_since_sent, tx_in_flight, sack);
	if (!too_high)
		return;

	/*
	 * Where within this segment the losses crossed the threshold: the
	 * prefix p with (lost_prev + p) / (inflight_prev + p) = LossThresh.
	 */
	inflight_prev = (int64_t)tx_in_flight - (int64_t)size;
	lost_prev = (int64_t)lost_since_sent - (int64_t)size;
	lost_prefix = ((int64_t)TCP_BBR_LOSS_THRESH * inflight_prev - (int64_t)TCP_BBR_UNIT * lost_prev) /
		      (int64_t)(TCP_BBR_UNIT - TCP_BBR_LOSS_THRESH);
	at_loss = inflight_prev + lost_prefix;
	if (at_loss < 0)
		at_loss = 0;

	/* The data in flight was too high (HandleInflightTooHigh): the long-term bound, then down from a probe. */
	bbr->prev_probe_too_high = 1;
	bbr->check_probe_loss = 0;
	if (!app_limited) {
		target = tcp_bbr_target_inflight(bbr);
		floor = (uint32_t)((uint64_t)target * TCP_BBR_BETA / TCP_BBR_UNIT);
		bbr->inflight_longterm = tcp_bbr_clamp((uint64_t)at_loss);
		if (bbr->inflight_longterm < floor)
			bbr->inflight_longterm = floor;
	}

	/* A probe that went too high goes down at once, to be undone if the losses were spurious. */
	if (bbr->state == TCP_BBR_PROBE_BW_UP) {
		bbr->undo_state = TCP_BBR_PROBE_BW_UP;
		tcp_bbr_start_probe_bw_down(bbr, now_us, bbr->random);
	}
}

/*
 * Takes the start of a loss recovery (OnEnterFastRecovery) or a timeout
 * (OnEnterRTO): the window and the model are saved, and a timeout leaves a
 * window of what is in flight and one segment more.
 */
void
tcp_bbr_recovery_enter(
	struct tcp_bbr *bbr,
	uint32_t cwnd,
	int timeout,
	uint32_t inflight,
	int in_recovery)
{
	/* Saves the window and the model as they were. */
	bbr->cwnd = cwnd;
	tcp_bbr_save_cwnd(bbr, in_recovery);
	tcp_bbr_save_state_upon_loss(bbr, in_recovery);

	/* A timeout sends one segment past what is in flight. */
	if (timeout)
		bbr->cwnd = tcp_bbr_clamp((uint64_t)inflight + bbr->mss);
}

/*
 * Takes the end of a loss recovery, every loss repaired: the window
 * returns to at least what it was when the recovery began; the next
 * acknowledgement bounds it by the model.
 */
void
tcp_bbr_recovery_exit(
	struct tcp_bbr *bbr,
	uint32_t cwnd)
{
	/* The window saved at the recovery's start, or the one now if larger. */
	bbr->cwnd = cwnd;
	tcp_bbr_restore_cwnd(bbr);
}

/*
 * Takes a loss recovery TCP found spurious (HandleSpuriousLossDetection):
 * the window and the bounds return to at least what they were, the loss
 * round is forgotten, and a probe the losses ended starts again.
 */
void
tcp_bbr_spurious(
	struct tcp_bbr *bbr,
	uint32_t cwnd)
{
	/* The window, the loss round and the full pipe estimator. */
	bbr->cwnd = cwnd;
	tcp_bbr_restore_cwnd(bbr);
	bbr->is_loss_in_round = 0;
	bbr->loss_events_in_round = 0;
	tcp_bbr_reset_full_bw(bbr);

	/* The bounds, at least as they were saved. */
	if (bbr->undo_bw_shortterm > bbr->bw_shortterm)
		bbr->bw_shortterm = bbr->undo_bw_shortterm;

	/* The short-term inflight bound, at least as it was saved. */
	if (bbr->undo_inflight_shortterm > bbr->inflight_shortterm)
		bbr->inflight_shortterm = bbr->undo_inflight_shortterm;

	/* The long-term inflight bound, at least as it was saved. */
	if (bbr->undo_inflight_longterm > bbr->inflight_longterm)
		bbr->inflight_longterm = bbr->undo_inflight_longterm;

	/* A Startup the losses ended starts again, outside ProbeRTT. */
	if (bbr->undo_state == TCP_BBR_STARTUP && bbr->state != TCP_BBR_STARTUP) {
		bbr->full_bw_reached = 0;
		if (bbr->state != TCP_BBR_PROBE_RTT)
			tcp_bbr_enter_startup(bbr);
	} else if (bbr->undo_state == TCP_BBR_PROBE_BW_UP && bbr->state != TCP_BBR_PROBE_BW_UP) {
		/* So does a bandwidth probe, from its refill. */
		if (bbr->state != TCP_BBR_PROBE_RTT)
			tcp_bbr_start_probe_bw_refill(bbr);
	}

	/* Nothing more to undo. */
	bbr->undo_state = TCP_BBR_UNDO_NONE;
}

/*
 * Takes a transmission (OnTransmit): one that starts again from idle, with
 * nothing in flight and the sending application-limited, paces at the
 * bandwidth in ProbeBW, and may end a ProbeRTT that has run its time
 * (HandleRestartFromIdle).
 */
void
tcp_bbr_transmit(
	struct tcp_bbr *bbr,
	uint32_t inflight,
	int app_limited,
	uint64_t now_us)
{
	int probe_bw;

	/* Only a restart from idle. */
	if (inflight != 0 || !app_limited)
		return;

	/* Marks the restart and starts a new extra-acked interval. */
	bbr->idle_restart = 1;
	bbr->extra_acked_interval_start_us = now_us;

	/* ProbeBW paces at the bandwidth; ProbeRTT may be over. */
	probe_bw = tcp_bbr_in_probe_bw(bbr);
	if (probe_bw)
		tcp_bbr_set_pacing_rate_with_gain(bbr, TCP_BBR_UNIT_PACING_GAIN);
	else if (bbr->state == TCP_BBR_PROBE_RTT)
		tcp_bbr_check_probe_rtt_done(bbr, now_us);
}

/* Starts a windowed maximum afresh with one value. */
static void
tcp_bbr_filter_reset(
	struct tcp_bbr_max_filter *filter,
	uint32_t time,
	uint64_t value)
{
	unsigned index;

	/* All three samples are the one. */
	for (index = 0; index < 3U; index++) {
		filter->value[index] = value;
		filter->time[index] = time;
	}
}

/*
 * Takes a value at a time into a windowed maximum of window time units and
 * gives the maximum of the window: a new best restarts it, as does a best
 * that has left the window; the second and third best of the later parts
 * of the window move up as the best ages out.
 */
static uint64_t
tcp_bbr_filter_update(
	struct tcp_bbr_max_filter *filter,
	uint32_t window,
	uint32_t time,
	uint64_t value)
{
	uint32_t age;

	/* A new best, or nothing left in the window: the value alone. */
	if (value >= filter->value[0] || time - filter->time[2] > window) {
		tcp_bbr_filter_reset(filter, time, value);
		return filter->value[0];
	}

	/* The value as the second or the third best. */
	if (value >= filter->value[1]) {
		filter->value[1] = value;
		filter->time[1] = time;
		filter->value[2] = value;
		filter->time[2] = time;
	} else if (value >= filter->value[2]) {
		filter->value[2] = value;
		filter->time[2] = time;
	}

	/* The best aged out of the window: the others move up, twice if the second has aged out too. */
	age = time - filter->time[0];
	if (age > window) {
		filter->value[0] = filter->value[1];
		filter->time[0] = filter->time[1];
		filter->value[1] = filter->value[2];
		filter->time[1] = filter->time[2];
		filter->value[2] = value;
		filter->time[2] = time;
		if (time - filter->time[0] > window) {
			filter->value[0] = filter->value[1];
			filter->time[0] = filter->time[1];
			filter->value[1] = filter->value[2];
			filter->time[1] = filter->time[2];
		}
	} else if (filter->time[1] == filter->time[0] && age > window / 4U) {
		/* A quarter of the window passed with one best: the value starts the later parts. */
		filter->value[1] = value;
		filter->time[1] = time;
		filter->value[2] = value;
		filter->time[2] = time;
	} else if (filter->time[2] == filter->time[1] && age > window / 2U) {
		/* Half of it passed with one second best: the value starts the last part. */
		filter->value[2] = value;
		filter->time[2] = time;
	}

	/* Succeeded: the best of the window. */
	return filter->value[0];
}

/* Holds a byte count to the largest window. */
static uint32_t
tcp_bbr_clamp(
	uint64_t value)
{
	/* No more than the largest window. */
	if (value > TCP_BBR_CWND_MAX)
		return TCP_BBR_CWND_MAX;

	/* Succeeded: it fits. */
	return (uint32_t)value;
}

/* Gives the least window that keeps the pipe full (BBR.MinPipeCwnd). */
static uint32_t
tcp_bbr_min_pipe(
	const struct tcp_bbr *bbr)
{
	/* Four segments. */
	return TCP_BBR_MIN_PIPE_SEGMENTS * bbr->mss;
}

/* Gives the send quantum (SetSendQuantum): a millisecond at the pacing rate, within two segments and 64 KB. */
static uint32_t
tcp_bbr_quantum(
	const struct tcp_bbr *bbr)
{
	uint64_t quantum;

	/* A millisecond's data at the pacing rate, at most 64 KB and at least two segments. */
	quantum = bbr->pacing_rate * TCP_BBR_QUANTUM_US / TCP_BBR_US_PER_S;
	if (quantum > TCP_BBR_QUANTUM_MAX)
		quantum = TCP_BBR_QUANTUM_MAX;

	/* At least the minimum number of segments. */
	if (quantum < (uint64_t)TCP_BBR_QUANTUM_MIN_SEGMENTS * bbr->mss)
		quantum = (uint64_t)TCP_BBR_QUANTUM_MIN_SEGMENTS * bbr->mss;

	/* Succeeded: the quantum. */
	return (uint32_t)quantum;
}

/*
 * Gives a gain times the bandwidth-delay product of a bandwidth
 * (BDPMultiple), noting the product of the model's bandwidth; the initial
 * window while no round trip was measured.
 */
static uint32_t
tcp_bbr_bdp_multiple(
	struct tcp_bbr *bbr,
	uint64_t bw,
	unsigned gain)
{
	uint64_t bdp;
	uint32_t scaled;

	/* No round trip yet. */
	if (bbr->min_rtt_us == TCP_BBR_INFINITE)
		return bbr->initial_cwnd;

	/* The product, kept when it is the model's. */
	bdp = bw * bbr->min_rtt_us / TCP_BBR_US_PER_S;
	if (bw == bbr->bw)
		bbr->bdp = tcp_bbr_clamp(bdp);

	/* The product times the gain. */
	scaled = tcp_bbr_clamp(bdp * gain / TCP_BBR_UNIT);

	/* Succeeded: the gain times the product. */
	return scaled;
}

/*
 * Gives a cap on the data in flight raised for the offload budget, the
 * least window and ProbeBW_UP's two segments more (QuantizationBudget).
 */
static uint32_t
tcp_bbr_quantization_budget(
	const struct tcp_bbr *bbr,
	uint32_t cap)
{
	uint32_t budget;
	uint32_t floor;

	/* At least three quanta, and the least window. */
	budget = TCP_BBR_OFFLOAD_QUANTA * tcp_bbr_quantum(bbr);
	if (cap < budget)
		cap = budget;

	/* The least pipe the window may be cut to. */
	floor = tcp_bbr_min_pipe(bbr);
	if (cap < floor)
		cap = floor;

	/* Two segments more while probing up. */
	if (bbr->state == TCP_BBR_PROBE_BW_UP)
		cap = tcp_bbr_clamp((uint64_t)cap + 2U * bbr->mss);

	/* Succeeded: the cap. */
	return cap;
}

/* Gives the data in flight a gain of a bandwidth's product calls for (Inflight). */
static uint32_t
tcp_bbr_inflight(
	struct tcp_bbr *bbr,
	uint64_t bw,
	unsigned gain)
{
	uint32_t cap;

	/* The gain's product, with the quantization budget. */
	cap = tcp_bbr_bdp_multiple(bbr, bw, gain);
	cap = tcp_bbr_quantization_budget(bbr, cap);

	/* Succeeded: the data in flight. */
	return cap;
}

/* Gives the long-term bound less the headroom left to other flows (InflightWithHeadroom). */
static uint32_t
tcp_bbr_inflight_with_headroom(
	const struct tcp_bbr *bbr)
{
	uint32_t headroom;
	uint32_t floor;
	uint32_t room;

	/* No bound. */
	if (bbr->inflight_longterm == TCP_BBR_INFINITE)
		return TCP_BBR_INFINITE;

	/* The headroom: 15 % of the bound, at least a segment. */
	headroom = (uint32_t)((uint64_t)bbr->inflight_longterm * TCP_BBR_HEADROOM / TCP_BBR_UNIT);
	if (headroom < bbr->mss)
		headroom = bbr->mss;

	/* The bound less it, at least the least window. */
	floor = tcp_bbr_min_pipe(bbr);
	room = 0;
	if (bbr->inflight_longterm > headroom)
		room = bbr->inflight_longterm - headroom;

	/* Never below the floor. */
	if (room < floor)
		room = floor;

	/* Succeeded: the room. */
	return room;
}

/* Gives the data BBR wants in flight: the product, unless a congestion cut the window below it (TargetInflight). */
static uint32_t
tcp_bbr_target_inflight(
	const struct tcp_bbr *bbr)
{
	/* The smaller of the product and the window. */
	if (bbr->bdp < bbr->cwnd)
		return bbr->bdp;

	/* Succeeded: the window. */
	return bbr->cwnd;
}

/* Tells whether the state is one of ProbeBW's. */
static int
tcp_bbr_in_probe_bw(
	const struct tcp_bbr *bbr)
{
	/* DOWN, CRUISE, REFILL and UP. */
	if (bbr->state == TCP_BBR_PROBE_BW_DOWN)
		return 1;

	/* CRUISE is a ProbeBW state. */
	if (bbr->state == TCP_BBR_PROBE_BW_CRUISE)
		return 1;

	/* REFILL is a ProbeBW state. */
	if (bbr->state == TCP_BBR_PROBE_BW_REFILL)
		return 1;

	/* UP is a ProbeBW state. */
	if (bbr->state == TCP_BBR_PROBE_BW_UP)
		return 1;

	/* Another state. */
	return 0;
}

/* Tells whether the state probes for bandwidth: Startup, REFILL and UP (IsProbingBW). */
static int
tcp_bbr_probing_bw(
	const struct tcp_bbr *bbr)
{
	/* The three that raise the rate. */
	if (bbr->state == TCP_BBR_STARTUP)
		return 1;

	/* REFILL raises the rate. */
	if (bbr->state == TCP_BBR_PROBE_BW_REFILL)
		return 1;

	/* UP raises the rate. */
	if (bbr->state == TCP_BBR_PROBE_BW_UP)
		return 1;

	/* Another state. */
	return 0;
}

/*
 * Tells whether a loss says the data in flight was too high
 * (IsInflightTooHigh): more than 2 % of it lost, or any loss without
 * SACK.
 */
static int
tcp_bbr_inflight_too_high(
	uint32_t lost,
	uint32_t tx_in_flight,
	int sack)
{
	uint64_t threshold;

	/* More than the threshold's share lost. */
	threshold = (uint64_t)tx_in_flight * TCP_BBR_LOSS_THRESH / TCP_BBR_UNIT;
	if ((uint64_t)lost > threshold)
		return 1;

	/* Any loss without SACK. */
	if (lost > 0 && !sack)
		return 1;

	/* Within the threshold. */
	return 0;
}

/* Starts a packet-timed round at what has been delivered (StartRound). */
static void
tcp_bbr_start_round(
	struct tcp_bbr *bbr)
{
	/* The round ends when a segment sent after now is delivered. */
	bbr->next_round_delivered = bbr->delivered;
}

/* Starts the full pipe estimator again (ResetFullBW). */
static void
tcp_bbr_reset_full_bw(
	struct tcp_bbr *bbr)
{
	/* No baseline and no round without growth. */
	bbr->full_bw = 0;
	bbr->full_bw_count = 0;
	bbr->full_bw_now = 0;
}

/* Lifts the short-term bounds (ResetShortTermModel). */
static void
tcp_bbr_reset_short_term(
	struct tcp_bbr *bbr)
{
	/* Neither bound set. */
	bbr->bw_shortterm = TCP_BBR_INFINITE_BW;
	bbr->inflight_shortterm = TCP_BBR_INFINITE;
}

/* Forgets the congestion signals of the round (ResetCongestionSignals). */
static void
tcp_bbr_reset_congestion_signals(
	struct tcp_bbr *bbr)
{
	/* No loss, no latest rate or volume. */
	bbr->is_loss_in_round = 0;
	bbr->loss_events_in_round = 0;
	bbr->bw_latest = 0;
	bbr->inflight_latest = 0;
}

/*
 * Saves the window as the last good one (SaveCwnd): the window itself
 * outside a recovery and ProbeRTT, else the larger of the two.
 */
static void
tcp_bbr_save_cwnd(
	struct tcp_bbr *bbr,
	int in_recovery)
{
	/* A window no recovery or ProbeRTT modulates is the good one. */
	if (!in_recovery && bbr->state != TCP_BBR_PROBE_RTT) {
		bbr->prior_cwnd = bbr->cwnd;
		return;
	}

	/* Else the larger. */
	if (bbr->cwnd > bbr->prior_cwnd)
		bbr->prior_cwnd = bbr->cwnd;
}

/* Brings the window back to at least the saved one (RestoreCwnd). */
static void
tcp_bbr_restore_cwnd(
	struct tcp_bbr *bbr)
{
	/* The larger of the window and the saved one. */
	if (bbr->prior_cwnd > bbr->cwnd)
		bbr->cwnd = bbr->prior_cwnd;
}

/* Saves the window and the bounds for an undo of the loss episode (SaveStateUponLoss). */
static void
tcp_bbr_save_state_upon_loss(
	struct tcp_bbr *bbr,
	int in_recovery)
{
	/* The window, and the bounds as they are; no state to return to yet. */
	tcp_bbr_save_cwnd(bbr, in_recovery);
	bbr->undo_state = TCP_BBR_UNDO_NONE;
	bbr->undo_bw_shortterm = bbr->bw_shortterm;
	bbr->undo_inflight_shortterm = bbr->inflight_shortterm;
	bbr->undo_inflight_longterm = bbr->inflight_longterm;
}

/* Enters Startup (EnterStartup). */
static void
tcp_bbr_enter_startup(
	struct tcp_bbr *bbr)
{
	/* Startup's gains. */
	bbr->state = TCP_BBR_STARTUP;
	bbr->pacing_gain = TCP_BBR_STARTUP_PACING_GAIN;
	bbr->cwnd_gain = TCP_BBR_DEFAULT_CWND_GAIN;
}

/* Enters Drain (EnterDrain). */
static void
tcp_bbr_enter_drain(
	struct tcp_bbr *bbr)
{
	/* Paces slowly, keeping the window, from this round. */
	bbr->state = TCP_BBR_DRAIN;
	bbr->pacing_gain = TCP_BBR_DRAIN_PACING_GAIN;
	bbr->cwnd_gain = TCP_BBR_DEFAULT_CWND_GAIN;
	bbr->drain_start_round = bbr->round_count;
}

/* Draws how long to wait before the next bandwidth probe (PickProbeWait): 0 or 1 round, and 2 to 3 s. */
static void
tcp_bbr_pick_probe_wait(
	struct tcp_bbr *bbr,
	uint32_t random)
{
	/* The rounds already counted toward Reno's bound, 0 or 1. */
	bbr->rounds_since_probe_up = random & 1U;

	/* The wall clock bound. */
	bbr->bw_probe_wait_us = TCP_BBR_PROBE_WAIT_BASE_US + (uint64_t)((random >> 1) % TCP_BBR_PROBE_WAIT_RANDOM_US);
}

/* Starts ProbeBW_DOWN (StartProbeBW_DOWN): a new cycle, below the bandwidth. */
static void
tcp_bbr_start_probe_bw_down(
	struct tcp_bbr *bbr,
	uint64_t now_us,
	uint32_t random)
{
	/* The signals and the long-term growth start again; the wait is drawn. */
	tcp_bbr_reset_congestion_signals(bbr);
	bbr->probe_up_acked_per_inc = TCP_BBR_INFINITE;
	tcp_bbr_pick_probe_wait(bbr, random);

	/* The cycle's clock and round; the probe's samples are judged until the round ends. */
	bbr->cycle_stamp_us = now_us;
	bbr->is_bw_probe_stopping = 1;
	tcp_bbr_start_round(bbr);

	/* DOWN's gains. */
	bbr->state = TCP_BBR_PROBE_BW_DOWN;
	bbr->pacing_gain = TCP_BBR_DOWN_PACING_GAIN;
	bbr->cwnd_gain = TCP_BBR_DEFAULT_CWND_GAIN;
}

/* Starts ProbeBW_CRUISE (StartProbeBW_CRUISE): at the bandwidth. */
static void
tcp_bbr_start_probe_bw_cruise(
	struct tcp_bbr *bbr)
{
	/* CRUISE's gains. */
	bbr->state = TCP_BBR_PROBE_BW_CRUISE;
	bbr->pacing_gain = TCP_BBR_UNIT_PACING_GAIN;
	bbr->cwnd_gain = TCP_BBR_DEFAULT_CWND_GAIN;
}

/* Starts ProbeBW_REFILL (StartProbeBW_REFILL): refills the pipe for a round before probing up. */
static void
tcp_bbr_start_probe_bw_refill(
	struct tcp_bbr *bbr)
{
	/* The short-term bounds are lifted and the growth starts from nothing. */
	tcp_bbr_reset_short_term(bbr);
	bbr->bw_probe_up_rounds = 0;
	bbr->bw_probe_up_acked = 0;
	bbr->prev_probe_precautionary = 0;
	bbr->is_bw_probe_stopping = 0;
	tcp_bbr_start_round(bbr);

	/* REFILL's gains. */
	bbr->state = TCP_BBR_PROBE_BW_REFILL;
	bbr->pacing_gain = TCP_BBR_UNIT_PACING_GAIN;
	bbr->cwnd_gain = TCP_BBR_DEFAULT_CWND_GAIN;
}

/* Starts ProbeBW_UP (StartProbeBW_UP): above the bandwidth, the full pipe estimator watching. */
static void
tcp_bbr_start_probe_bw_up(
	struct tcp_bbr *bbr,
	const struct tcp_bbr_sample *sample)
{
	/* A round, the estimator from this rate. */
	tcp_bbr_start_round(bbr);
	tcp_bbr_reset_full_bw(bbr);
	bbr->full_bw = sample->rate;

	/* UP's gains, and the first step of the long-term growth. */
	bbr->state = TCP_BBR_PROBE_BW_UP;
	bbr->pacing_gain = TCP_BBR_UP_PACING_GAIN;
	bbr->cwnd_gain = TCP_BBR_UP_CWND_GAIN;
	tcp_bbr_raise_longterm_slope(bbr);
}

/* Doubles the long-term bound's growth for the next round (RaiseInflightLongtermSlope). */
static void
tcp_bbr_raise_longterm_slope(
	struct tcp_bbr *bbr)
{
	uint32_t growth;
	uint32_t per_inc;

	/* The segments the bound grows this round, 1, 2, 4 and on. */
	growth = 1U << bbr->bw_probe_up_rounds;
	if (bbr->bw_probe_up_rounds < TCP_BBR_PROBE_UP_ROUNDS_MAX)
		bbr->bw_probe_up_rounds++;

	/* The data acknowledged for each segment of growth: the window over it, at least a segment. */
	per_inc = bbr->cwnd / growth;
	if (per_inc < bbr->mss)
		per_inc = bbr->mss;

	/* Keeps the increment at least one segment. */
	bbr->probe_up_acked_per_inc = per_inc;
}

/* Grows the long-term bound while ProbeBW_UP fills it (ProbeInflightLongtermUpward). */
static void
tcp_bbr_probe_longterm_upward(
	struct tcp_bbr *bbr,
	const struct tcp_bbr_sample *sample)
{
	uint32_t delta;

	/* Only a bound the window fills and the sending reaches grows. */
	if (!sample->cwnd_limited || bbr->cwnd < bbr->inflight_longterm)
		return;

	/* A segment for each probe_up_acked_per_inc acknowledged. */
	bbr->bw_probe_up_acked += sample->newly_acked;
	if (bbr->bw_probe_up_acked >= bbr->probe_up_acked_per_inc) {
		delta = bbr->bw_probe_up_acked / bbr->probe_up_acked_per_inc;
		bbr->bw_probe_up_acked -= delta * bbr->probe_up_acked_per_inc;
		bbr->inflight_longterm = tcp_bbr_clamp((uint64_t)bbr->inflight_longterm + (uint64_t)delta * bbr->mss);
	}

	/* Faster each round. */
	if (bbr->round_start)
		tcp_bbr_raise_longterm_slope(bbr);
}

/*
 * Follows the end of a probe's samples and raises the long-term bound
 * while the losses are within the threshold (AdaptLongTermModel); tells
 * whether it chose the next state.
 */
static int
tcp_bbr_adapt_long_term_model(
	struct tcp_bbr *bbr,
	const struct tcp_bbr_sample *sample)
{
	int probe_bw;
	int too_high;

	/* The round after a probe ends its samples: the filter's cycle advances, and a precautionary probe that lost nothing probes again. */
	probe_bw = tcp_bbr_in_probe_bw(bbr);
	if (bbr->is_bw_probe_stopping && bbr->round_start) {
		bbr->check_probe_loss = 0;
		bbr->is_bw_probe_stopping = 0;
		if (probe_bw && !sample->app_limited) {
			bbr->max_bw_slot[0] = bbr->max_bw_slot[1];
			bbr->max_bw_slot[1] = 0;
		}

		/* A precautionary stop that did not find the bandwidth too high goes on to refill. */
		if (probe_bw && bbr->prev_probe_precautionary && !bbr->prev_probe_too_high) {
			tcp_bbr_start_probe_bw_refill(bbr);
			return 1;
		}
	}

	/* Losses past the threshold raise nothing. */
	too_high = tcp_bbr_inflight_too_high(sample->lost, sample->tx_in_flight, sample->sack);
	if (too_high)
		return 0;

	/* No bound to raise. */
	if (bbr->inflight_longterm == TCP_BBR_INFINITE)
		return 0;

	/* The bound is at least what was in flight safely, and grows in UP. */
	if (sample->tx_in_flight > bbr->inflight_longterm)
		bbr->inflight_longterm = sample->tx_in_flight;

	/* Raises the bound in UP. */
	if (bbr->state == TCP_BBR_PROBE_BW_UP)
		tcp_bbr_probe_longterm_upward(bbr, sample);

	/* No state chosen. */
	return 0;
}

/*
 * Tells whether DOWN or CRUISE has waited long enough to probe, by the
 * wall clock or by Reno's rounds, and starts the refill then
 * (IsTimeToProbeBW, IsRenoCoexistenceProbeTime).
 */
static int
tcp_bbr_time_to_probe_bw(
	struct tcp_bbr *bbr,
	uint64_t now_us)
{
	uint32_t reno_rounds;
	uint32_t target;

	/* The wall clock wait. */
	if (now_us > bbr->cycle_stamp_us + bbr->bw_probe_wait_us) {
		tcp_bbr_start_probe_bw_refill(bbr);
		return 1;
	}

	/* The rounds a Reno flow takes to grow by the target, in segments, at most 63. */
	target = tcp_bbr_target_inflight(bbr);
	reno_rounds = TCP_BBR_RENO_ROUNDS_MAX;
	if (bbr->mss != 0 && target / bbr->mss < reno_rounds)
		reno_rounds = target / bbr->mss;

	/* Starts to refill after as many rounds as Reno would take. */
	if (bbr->rounds_since_probe_up >= reno_rounds) {
		tcp_bbr_start_probe_bw_refill(bbr);
		return 1;
	}

	/* Not yet. */
	return 0;
}

/* Tells whether DOWN has drained to the headroom and the product, to cruise (IsTimeToCruise). */
static int
tcp_bbr_time_to_cruise(
	struct tcp_bbr *bbr,
	const struct tcp_bbr_sample *sample)
{
	uint32_t headroom;
	uint32_t bdp;

	/* Not within the headroom. */
	headroom = tcp_bbr_inflight_with_headroom(bbr);
	if (sample->inflight > headroom)
		return 0;

	/* Not within the product. */
	bdp = tcp_bbr_inflight(bbr, bbr->max_bw, TCP_BBR_UNIT);
	if (sample->inflight > bdp)
		return 0;

	/* Drained. */
	return 1;
}

/*
 * Tells whether UP has gone far enough (IsTimeToGoDown): the data in
 * flight reached the bound a probe that lost too much set, or the pipe is
 * full; a window held by the long-term bound restarts the full pipe
 * estimator instead.
 */
static int
tcp_bbr_time_to_go_down(
	struct tcp_bbr *bbr,
	const struct tcp_bbr_sample *sample)
{
	/* Precautionary deceleration at the bound of a probe that went too high. */
	if (bbr->prev_probe_too_high && sample->inflight >= bbr->inflight_longterm) {
		bbr->prev_probe_precautionary = 1;
		return 1;
	}

	/* The bound limits the bandwidth: the estimator starts from this rate. */
	if (sample->cwnd_limited && bbr->cwnd >= bbr->inflight_longterm) {
		tcp_bbr_reset_full_bw(bbr);
		bbr->full_bw = sample->rate;
		return 0;
	}

	/* The pipe is full. */
	if (bbr->full_bw_now)
		return 1;

	/* Not yet. */
	return 0;
}

/* Moves ProbeBW's cycle on (UpdateProbeBWCyclePhase). */
static void
tcp_bbr_update_probe_bw_cycle(
	struct tcp_bbr *bbr,
	const struct tcp_bbr_sample *sample,
	uint64_t now_us)
{
	int decided;
	int probe_bw;
	int due;

	/* Only after Startup filled the pipe, and only from ProbeBW's states. */
	if (!bbr->full_bw_reached)
		return;

	/* Lets the long-term model decide first. */
	decided = tcp_bbr_adapt_long_term_model(bbr, sample);
	if (decided)
		return;

	/* The rest is ProbeBW's. */
	probe_bw = tcp_bbr_in_probe_bw(bbr);
	if (!probe_bw)
		return;

	/* The state's next step. */
	switch (bbr->state) {
	case TCP_BBR_PROBE_BW_DOWN:
		/* To probe, or to cruise once drained. */
		due = tcp_bbr_time_to_probe_bw(bbr, now_us);
		if (due)
			break;

		/* Cruises once the pipe is full enough. */
		due = tcp_bbr_time_to_cruise(bbr, sample);
		if (due)
			tcp_bbr_start_probe_bw_cruise(bbr);

		break;
	case TCP_BBR_PROBE_BW_CRUISE:
		/* To probe. */
		(void)tcp_bbr_time_to_probe_bw(bbr, now_us);
		break;
	case TCP_BBR_PROBE_BW_REFILL:
		/* One round of refill, then up, its losses judged. */
		if (bbr->round_start) {
			bbr->check_probe_loss = 1;
			tcp_bbr_start_probe_bw_up(bbr, sample);
		}

		break;
	default:
		/* UP: down once it has gone far enough. */
		due = tcp_bbr_time_to_go_down(bbr, sample);
		if (due) {
			bbr->prev_probe_too_high = 0;
			tcp_bbr_start_probe_bw_down(bbr, now_us, sample->random);
		}

		break;
	}
}

/*
 * Counts the rounds and takes the delivery rate into the bandwidth filter
 * (UpdateMaxBw, UpdateRound): an application-limited rate only when it
 * is no less than the bandwidth.
 */
static void
tcp_bbr_update_max_bw(
	struct tcp_bbr *bbr,
	const struct tcp_bbr_sample *sample)
{
	/* A round ends when a segment sent after it began is delivered. */
	bbr->round_start = 0;
	if (sample->has_rate && sample->prior_delivered >= bbr->next_round_delivered) {
		tcp_bbr_start_round(bbr);
		bbr->round_count++;
		bbr->rounds_since_probe_up++;
		bbr->round_start = 1;
	}

	/* The rate into this cycle's slot. */
	if (sample->rate == 0)
		return;

	/* An application-limited sample below the maximum says nothing. */
	if (sample->rate < bbr->max_bw && sample->app_limited)
		return;

	/* Keeps the largest rate of the cycle. */
	if (sample->rate > bbr->max_bw_slot[1])
		bbr->max_bw_slot[1] = sample->rate;

	/* The bandwidth: the better of the two cycles. */
	bbr->max_bw = bbr->max_bw_slot[0];
	if (bbr->max_bw_slot[1] > bbr->max_bw)
		bbr->max_bw = bbr->max_bw_slot[1];
}

/*
 * Takes the congestion signals (UpdateCongestionSignals): the bandwidth,
 * and at the end of a loss round outside a probe, a round that lost
 * cuts the short-term bounds (AdaptLowerBoundsFromCongestion).
 */
static void
tcp_bbr_update_congestion_signals(
	struct tcp_bbr *bbr,
	const struct tcp_bbr_sample *sample)
{
	uint64_t bw_cut;
	uint32_t inflight_cut;
	int probing;

	/* The bandwidth. */
	tcp_bbr_update_max_bw(bbr, sample);

	/* Only at the end of a loss round. */
	if (!bbr->loss_round_start)
		return;

	/* A round with a loss outside a probe: the bounds from the model, then cut to 0.7, no lower than the latest round's. */
	probing = tcp_bbr_probing_bw(bbr);
	if (!probing && bbr->is_loss_in_round) {
		if (bbr->bw_shortterm == TCP_BBR_INFINITE_BW)
			bbr->bw_shortterm = bbr->max_bw;

		/* The short-term inflight starts from the window when it was not set. */
		if (bbr->inflight_shortterm == TCP_BBR_INFINITE)
			bbr->inflight_shortterm = bbr->cwnd;

		/* Cuts the bandwidth by beta, but not below the latest round's. */
		bw_cut = bbr->bw_shortterm / TCP_BBR_UNIT * TCP_BBR_BETA;
		bbr->bw_shortterm = bbr->bw_latest;
		if (bw_cut > bbr->bw_shortterm)
			bbr->bw_shortterm = bw_cut;

		/* Cuts the inflight by beta, but not below the latest round's. */
		inflight_cut = (uint32_t)((uint64_t)bbr->inflight_shortterm * TCP_BBR_BETA / TCP_BBR_UNIT);
		bbr->inflight_shortterm = bbr->inflight_latest;
		if (inflight_cut > bbr->inflight_shortterm)
			bbr->inflight_shortterm = inflight_cut;
	}

	/* The next round starts without a loss. */
	bbr->is_loss_in_round = 0;
}

/*
 * Estimates the data acknowledged beyond what the bandwidth explains, the
 * aggregation of acknowledgements, as a maximum over ten rounds (one in
 * Startup) (UpdateACKAggregation).
 */
static void
tcp_bbr_update_ack_aggregation(
	struct tcp_bbr *bbr,
	const struct tcp_bbr_sample *sample,
	uint64_t now_us)
{
	uint64_t interval_us;
	uint64_t expected;
	uint64_t extra;
	uint32_t window;

	/* What the bandwidth delivers over the interval; an interval running behind it starts again. */
	interval_us = now_us - bbr->extra_acked_interval_start_us;
	expected = bbr->bw / TCP_BBR_UNIT * interval_us / (TCP_BBR_US_PER_S / TCP_BBR_UNIT);
	if (bbr->extra_acked_delivered <= expected) {
		bbr->extra_acked_delivered = 0;
		bbr->extra_acked_interval_start_us = now_us;
		expected = 0;
	}

	/* The excess, within the window. */
	bbr->extra_acked_delivered += sample->newly_acked;
	extra = 0;
	if (bbr->extra_acked_delivered > expected)
		extra = bbr->extra_acked_delivered - expected;

	/* At most the window. */
	if (extra > bbr->cwnd)
		extra = bbr->cwnd;

	/* Its maximum over the rounds. */
	window = 1U;
	if (bbr->full_bw_reached)
		window = TCP_BBR_EXTRA_ACKED_ROUNDS;

	/* Keeps the maximum over the window of rounds. */
	bbr->extra_acked = tcp_bbr_filter_update(&bbr->extra_acked_filter, window, bbr->round_count, extra);
}

/*
 * Watches for the pipe to fill (CheckFullBWReached): three rounds in a row
 * whose rate grew less than 1.25 times, application-limited ones aside.
 */
static void
tcp_bbr_check_full_bw(
	struct tcp_bbr *bbr,
	const struct tcp_bbr_sample *sample)
{
	uint64_t growth;

	/* Only at a round's start, with a rate the application did not limit. */
	if (bbr->full_bw_now || !bbr->round_start || sample->app_limited)
		return;

	/* Still growing: a new baseline. */
	growth = bbr->full_bw / TCP_BBR_UNIT * TCP_BBR_FULL_BW_GROWTH;
	if (sample->rate >= growth) {
		tcp_bbr_reset_full_bw(bbr);
		bbr->full_bw = sample->rate;
		return;
	}

	/* Another round without much growth; three fill the pipe. */
	bbr->full_bw_count++;
	if (bbr->full_bw_count >= TCP_BBR_FULL_BW_COUNT) {
		bbr->full_bw_now = 1;
		bbr->full_bw_reached = 1;
	}
}

/*
 * Ends Startup when the pipe is full (CheckStartupDone), or when a loss
 * round in a recovery lost too much, six loss events with SACK
 * (CheckStartupHighLoss).
 */
static void
tcp_bbr_check_startup_done(
	struct tcp_bbr *bbr,
	const struct tcp_bbr_sample *sample)
{
	int too_high;

	/* The losses of a round in a recovery in Startup. */
	if (!bbr->full_bw_reached && bbr->loss_round_start && sample->in_recovery &&
	    (bbr->loss_events_in_round >= TCP_BBR_STARTUP_FULL_LOSS_COUNT || !sample->sack)) {
		too_high = tcp_bbr_inflight_too_high(sample->lost, sample->tx_in_flight, sample->sack);
		if (too_high) {
			bbr->undo_state = TCP_BBR_STARTUP;
			bbr->full_bw_reached = 1;
			bbr->inflight_longterm = bbr->bdp;
			if (bbr->inflight_latest > bbr->inflight_longterm)
				bbr->inflight_longterm = bbr->inflight_latest;
		}
	}

	/* A full pipe drains. */
	if (bbr->state == TCP_BBR_STARTUP && bbr->full_bw_reached)
		tcp_bbr_enter_drain(bbr);
}

/* Ends Drain once the data in flight is down to the product, or after three rounds (CheckDrainDone). */
static void
tcp_bbr_check_drain_done(
	struct tcp_bbr *bbr,
	const struct tcp_bbr_sample *sample,
	uint64_t now_us)
{
	uint32_t bdp;

	/* Only Drain. */
	if (bbr->state != TCP_BBR_DRAIN)
		return;

	/* Drained, or long enough. */
	bdp = tcp_bbr_inflight(bbr, bbr->bw, TCP_BBR_UNIT);
	if (sample->inflight <= bdp || bbr->round_count > bbr->drain_start_round + TCP_BBR_DRAIN_ROUNDS_MAX)
		tcp_bbr_start_probe_bw_down(bbr, now_us, sample->random);
}

/*
 * Keeps the least round trip of the last ten seconds (UpdateMinRTT); one
 * that has expired is replaced by the next sample, and sets the window
 * ProbeRTT will hold.
 */
static void
tcp_bbr_update_min_rtt(
	struct tcp_bbr *bbr,
	const struct tcp_bbr_sample *sample,
	uint64_t now_us)
{
	/* Expired after ten seconds. */
	bbr->min_rtt_expired = 0;
	if (now_us > bbr->min_rtt_stamp_us + TCP_BBR_MIN_RTT_FILTER_US)
		bbr->min_rtt_expired = 1;

	/* An expired round trip floor sets the ProbeRTT window. */
	if (bbr->min_rtt_expired)
		bbr->probe_rtt_cwnd = tcp_bbr_bdp_multiple(bbr, bbr->bw, TCP_BBR_PROBE_RTT_CWND_GAIN);

	/* A smaller sample, or any once expired. */
	if (sample->rtt_us != 0 && (sample->rtt_us < bbr->min_rtt_us || bbr->min_rtt_expired)) {
		bbr->min_rtt_us = sample->rtt_us;
		bbr->min_rtt_stamp_us = now_us;
	}
}

/* Gives the window ProbeRTT holds (ProbeRTTCwnd): half the product, within the one noted, at least the least window. */
static uint32_t
tcp_bbr_probe_rtt_cwnd(
	struct tcp_bbr *bbr)
{
	uint32_t cwnd;
	uint32_t floor;

	/* Half the product, no more than noted when the round trip expired. */
	cwnd = tcp_bbr_bdp_multiple(bbr, bbr->bw, TCP_BBR_PROBE_RTT_CWND_GAIN);
	if (cwnd > bbr->probe_rtt_cwnd)
		cwnd = bbr->probe_rtt_cwnd;

	/* At least the least window. */
	floor = tcp_bbr_min_pipe(bbr);
	if (cwnd < floor)
		cwnd = floor;

	/* Succeeded: the window. */
	return cwnd;
}

/* Leaves ProbeRTT (ExitProbeRTT): to cruise once the pipe was filled, else back to Startup. */
static void
tcp_bbr_exit_probe_rtt(
	struct tcp_bbr *bbr,
	uint64_t now_us)
{
	/* The short-term bounds lifted. */
	tcp_bbr_reset_short_term(bbr);

	/* A new cycle, cruising; or Startup again. */
	if (bbr->full_bw_reached) {
		tcp_bbr_start_probe_bw_down(bbr, now_us, bbr->random);
		tcp_bbr_start_probe_bw_cruise(bbr);
	} else {
		tcp_bbr_enter_startup(bbr);
	}
}

/* Ends ProbeRTT once its time has passed (CheckProbeRTTDone): the next one is ten seconds on. */
static void
tcp_bbr_check_probe_rtt_done(
	struct tcp_bbr *bbr,
	uint64_t now_us)
{
	/* Not yet. */
	if (bbr->probe_rtt_done_stamp_us == 0 || now_us <= bbr->probe_rtt_done_stamp_us)
		return;

	/* The round trip holds for another ten seconds; the window comes back. */
	bbr->min_rtt_stamp_us = now_us;
	tcp_bbr_restore_cwnd(bbr);
	tcp_bbr_exit_probe_rtt(bbr, now_us);
}

/*
 * Enters ProbeRTT when the least round trip expired outside a restart from
 * idle, and runs it (CheckProbeRTT, HandleProbeRTT): once the data in
 * flight is down to its window, it holds for 200 ms and a round.
 */
static void
tcp_bbr_check_probe_rtt(
	struct tcp_bbr *bbr,
	const struct tcp_bbr_sample *sample,
	uint64_t now_us)
{
	uint32_t probe_cwnd;

	/* An expired round trip enters ProbeRTT, the window saved. */
	if (bbr->state != TCP_BBR_PROBE_RTT && bbr->min_rtt_expired && !bbr->idle_restart) {
		tcp_bbr_save_cwnd(bbr, sample->in_recovery);
		bbr->state = TCP_BBR_PROBE_RTT;
		bbr->pacing_gain = TCP_BBR_UNIT_PACING_GAIN;
		bbr->cwnd_gain = TCP_BBR_PROBE_RTT_CWND_GAIN;
		bbr->probe_rtt_done_stamp_us = 0;
		bbr->is_bw_probe_stopping = 1;
		tcp_bbr_start_round(bbr);
	}

	/* ProbeRTT's rates are not samples of the bandwidth; its end waits for the data in flight to fall. */
	if (bbr->state == TCP_BBR_PROBE_RTT) {
		bbr->mark_app_limited = 1;
		probe_cwnd = tcp_bbr_probe_rtt_cwnd(bbr);
		if (bbr->probe_rtt_done_stamp_us == 0 && sample->inflight <= probe_cwnd) {
			bbr->probe_rtt_done_stamp_us = now_us + TCP_BBR_PROBE_RTT_US;
			bbr->probe_rtt_round_done = 0;
			tcp_bbr_start_round(bbr);
		} else if (bbr->probe_rtt_done_stamp_us != 0) {
			/* A round and the time. */
			if (bbr->round_start)
				bbr->probe_rtt_round_done = 1;

			/* A finished round with the time up ends ProbeRTT. */
			if (bbr->probe_rtt_round_done)
				tcp_bbr_check_probe_rtt_done(bbr, now_us);
		}
	}

	/* Data delivered ends a restart from idle. */
	if (sample->newly_acked > 0)
		bbr->idle_restart = 0;
}

/*
 * Sets the pacing rate to a gain times the bandwidth, 1 % below
 * (SetPacingRateWithGain): only up until the pipe has been filled, and
 * not before a bandwidth was measured.
 */
static void
tcp_bbr_set_pacing_rate_with_gain(
	struct tcp_bbr *bbr,
	unsigned gain)
{
	uint64_t rate;

	/* No bandwidth yet: the initial rate stays. */
	if (bbr->bw == 0)
		return;

	/* The gain times the bandwidth, less the margin; lower only once the pipe was filled. */
	rate = bbr->bw / TCP_BBR_UNIT * gain / TCP_BBR_UNIT * (TCP_BBR_UNIT - TCP_BBR_PACING_MARGIN);
	if (bbr->full_bw_reached || rate > bbr->pacing_rate)
		bbr->pacing_rate = rate;
}

/*
 * Sets the window (SetCwnd): toward the model's cap on the data in flight
 * (the window gain's product, the aggregation and the quantization budget)
 * by no more than what was acknowledged, freely before the pipe was
 * filled; at least the least window; within ProbeRTT's window and the
 * bounds the losses set (BoundCwndForProbeRTT, BoundCwndForModel).
 */
static void
tcp_bbr_set_cwnd(
	struct tcp_bbr *bbr,
	const struct tcp_bbr_sample *sample)
{
	uint32_t cap;
	uint32_t floor;
	uint64_t grown;
	int probe_bw;

	/* The model's cap on the data in flight (UpdateMaxInflight). */
	cap = tcp_bbr_bdp_multiple(bbr, bbr->bw, bbr->cwnd_gain);
	cap = tcp_bbr_clamp((uint64_t)cap + bbr->extra_acked);
	bbr->max_inflight = tcp_bbr_quantization_budget(bbr, cap);

	/* Growth by what was acknowledged, within the cap once the pipe was filled. */
	grown = (uint64_t)bbr->cwnd + sample->newly_acked;
	if (bbr->full_bw_reached) {
		if (grown > bbr->max_inflight)
			grown = bbr->max_inflight;

		/* Takes the window the growth gives. */
		bbr->cwnd = tcp_bbr_clamp(grown);
	} else if (bbr->cwnd < bbr->max_inflight || sample->delivered_total < bbr->initial_cwnd) {
		bbr->cwnd = tcp_bbr_clamp(grown);
	}

	/* At least the least window. */
	floor = tcp_bbr_min_pipe(bbr);
	if (bbr->cwnd < floor)
		bbr->cwnd = floor;

	/* ProbeRTT's window. */
	if (bbr->state == TCP_BBR_PROBE_RTT) {
		cap = tcp_bbr_probe_rtt_cwnd(bbr);
		if (bbr->cwnd > cap)
			bbr->cwnd = cap;
	}

	/* The long-term bound while probing, less the headroom in CRUISE and ProbeRTT. */
	cap = TCP_BBR_INFINITE;
	probe_bw = tcp_bbr_in_probe_bw(bbr);
	if (probe_bw && bbr->state != TCP_BBR_PROBE_BW_CRUISE)
		cap = bbr->inflight_longterm;
	else if (bbr->state == TCP_BBR_PROBE_RTT || bbr->state == TCP_BBR_PROBE_BW_CRUISE)
		cap = tcp_bbr_inflight_with_headroom(bbr);

	/* The short-term bound, and the least window under both. */
	if (bbr->inflight_shortterm < cap)
		cap = bbr->inflight_shortterm;

	/* At least the floor. */
	if (cap < floor)
		cap = floor;

	/* The window stays under the cap. */
	if (bbr->cwnd > cap)
		bbr->cwnd = cap;
}
