/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * BBR congestion control, version 3, apart from TCP's state so that it can
 * be checked on its own: the model of the path (its bandwidth and least
 * round trip, and the bounds on the data in flight that losses set), the
 * state machine, and the congestion window and pacing rate the model
 * gives.  TCP measures the delivery rate and the losses and hands them in
 * a sample at each acknowledgement; it sends within the window and at the
 * rate given back.  Windows and data are in bytes, rates in bytes a
 * second, times in microseconds; everything is integer.
 *
 * Procedure referenced: the IETF's draft-ietf-ccwg-bbr-07 (BBR Congestion
 * Control, BBRv3), sections 4 and 5.
 */

#ifndef KERN_KERN_NET_TCP_BBR_H
#define KERN_KERN_NET_TCP_BBR_H

#include <stdint.h>

/* The largest window BBR gives (TCP_CWND_MAX in tcp.c). */
#define TCP_BBR_CWND_MAX 0x40000000U

/* BBR's states (the draft's section 5.1), numbered as net.tcpstats gives them (TCP_STATS_BBR_*). */
#define TCP_BBR_STARTUP		0U
#define TCP_BBR_DRAIN		1U
#define TCP_BBR_PROBE_BW_DOWN	2U
#define TCP_BBR_PROBE_BW_CRUISE	3U
#define TCP_BBR_PROBE_BW_REFILL	4U
#define TCP_BBR_PROBE_BW_UP	5U
#define TCP_BBR_PROBE_RTT	6U

/*
 * A windowed maximum (Kathleen Nichols' filter, as Linux's lib/win_minmax
 * keeps it): the best value of the window and the second and third best
 * of its later parts, each with the time it was taken.
 */
struct tcp_bbr_max_filter {
	uint64_t value[3];
	uint32_t time[3];
};

/*
 * What one acknowledgement tells BBR (the draft's RS and C), which TCP
 * fills after it has taken the acknowledgement's cumulative and selective
 * parts.
 *
 * has_rate says the acknowledgement delivered data, of which its newest
 * segment makes the sample: rate is the delivery rate (0 when the
 * interval was shorter than the least round trip), delivered the data
 * delivered over the interval, prior_delivered what had been delivered
 * when that segment went, tx_in_flight what was in flight then, lost the
 * data marked lost since, and app_limited that the sending was limited by
 * the application then.  rtt_us is the round trip of the acknowledgement (0:
 * none).  delivered_total is everything delivered so far (C.delivered),
 * newly_acked what this acknowledgement delivered, newly_lost what it had
 * marked lost, inflight what is in flight after it, cwnd the window, mss
 * the segment size; cwnd_limited says the window held the sending back in
 * this round, in_recovery that a loss recovery runs, and sack that the
 * connection has selective acknowledgements.  random is a random value
 * for the times BBR draws.
 */
struct tcp_bbr_sample {
	uint64_t rate;
	uint64_t delivered;
	uint64_t prior_delivered;
	uint64_t delivered_total;
	uint32_t tx_in_flight;
	uint32_t lost;
	uint32_t rtt_us;
	uint32_t newly_acked;
	uint32_t newly_lost;
	uint32_t inflight;
	uint32_t cwnd;
	uint32_t mss;
	uint32_t random;
	uint8_t has_rate;
	uint8_t app_limited;
	uint8_t cwnd_limited;
	uint8_t in_recovery;
	uint8_t sack;
};

/*
 * One connection's BBR, as the draft names its state (BBR.*): the state
 * and its gains (per mille), the model, the rounds, and what is saved to
 * restore after a loss recovery or ProbeRTT, or after a recovery found
 * spurious.  pacing_rate and cwnd are what the model gives the connection;
 * delivered, mss and random are the connection's, as the last
 * acknowledgement gave them;
 * mark_app_limited asks TCP to mark the sending application-limited (the
 * draft's MarkConnectionAppLimited, in ProbeRTT).
 */
struct tcp_bbr {
	unsigned state;
	unsigned pacing_gain;
	unsigned cwnd_gain;
	uint64_t pacing_rate;
	uint32_t cwnd;
	uint32_t initial_cwnd;
	uint8_t mark_app_limited;
	uint64_t delivered;
	uint32_t mss;
	uint32_t random;

	/* The model: the bandwidth (max_bw with its filter of two cycles, bw after the short-term bound) and the least round trip. */
	uint64_t max_bw_slot[2];
	uint64_t max_bw;
	uint64_t bw;
	uint64_t bw_shortterm;
	uint64_t bw_latest;
	uint32_t min_rtt_us;
	uint64_t min_rtt_stamp_us;
	uint8_t min_rtt_expired;
	uint32_t bdp;
	uint32_t max_inflight;
	uint32_t inflight_longterm;
	uint32_t inflight_shortterm;
	uint32_t inflight_latest;

	/* The aggregation of acknowledgements (BBR.extra_acked) and its filter of rounds. */
	struct tcp_bbr_max_filter extra_acked_filter;
	uint64_t extra_acked;
	uint64_t extra_acked_interval_start_us;
	uint64_t extra_acked_delivered;

	/* The packet-timed rounds. */
	uint64_t next_round_delivered;
	uint32_t round_count;
	uint8_t round_start;

	/* Startup's full pipe estimator. */
	uint64_t full_bw;
	unsigned full_bw_count;
	uint8_t full_bw_now;
	uint8_t full_bw_reached;
	uint32_t drain_start_round;

	/* The loss rounds and the congestion signals. */
	uint64_t loss_round_delivered;
	uint8_t loss_round_start;
	uint8_t is_loss_in_round;
	unsigned loss_events_in_round;

	/* ProbeBW's cycle. */
	uint64_t cycle_stamp_us;
	uint64_t bw_probe_wait_us;
	uint32_t rounds_since_probe_up;
	uint32_t probe_up_acked_per_inc;
	uint32_t bw_probe_up_acked;
	unsigned bw_probe_up_rounds;
	uint8_t check_probe_loss;
	uint8_t prev_probe_too_high;
	uint8_t prev_probe_precautionary;
	uint8_t is_bw_probe_stopping;

	/* ProbeRTT. */
	uint64_t probe_rtt_done_stamp_us;
	uint32_t probe_rtt_cwnd;
	uint8_t probe_rtt_round_done;
	uint8_t idle_restart;

	/* The window saved across a loss recovery or ProbeRTT, and the model saved for an undo. */
	uint32_t prior_cwnd;
	unsigned undo_state;
	uint64_t undo_bw_shortterm;
	uint32_t undo_inflight_shortterm;
	uint32_t undo_inflight_longterm;
};

void
tcp_bbr_init(
	struct tcp_bbr *bbr,
	uint32_t cwnd,
	uint32_t srtt_us,
	uint64_t now_us);

void
tcp_bbr_ack(
	struct tcp_bbr *bbr,
	const struct tcp_bbr_sample *sample,
	uint64_t now_us);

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
	uint64_t now_us);

void
tcp_bbr_recovery_enter(
	struct tcp_bbr *bbr,
	uint32_t cwnd,
	int timeout,
	uint32_t inflight,
	int in_recovery);

void
tcp_bbr_recovery_exit(
	struct tcp_bbr *bbr,
	uint32_t cwnd);

void
tcp_bbr_spurious(
	struct tcp_bbr *bbr,
	uint32_t cwnd);

void
tcp_bbr_transmit(
	struct tcp_bbr *bbr,
	uint32_t inflight,
	int app_limited,
	uint64_t now_us);

#endif
