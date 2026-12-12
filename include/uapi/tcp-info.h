/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The state of one TCP connection, as getsockopt(TCP_INFO) gives it.
 */

#ifndef KERN_UAPI_TCP_INFO_H
#define KERN_UAPI_TCP_INFO_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/*
 * The connection's state in tcpi_state, numbered as FreeBSD's
 * <netinet/tcp_fsm.h> numbers them (not as net.tcpstats does).
 *
 * Values referenced: FreeBSD 15.0-RELEASE sys/netinet/tcp_fsm.h (TCPS_*).
 */
#define TCPS_CLOSED		0
#define TCPS_LISTEN		1
#define TCPS_SYN_SENT		2
#define TCPS_SYN_RECEIVED	3
#define TCPS_ESTABLISHED	4
#define TCPS_CLOSE_WAIT		5
#define TCPS_FIN_WAIT_1		6
#define TCPS_CLOSING		7
#define TCPS_LAST_ACK		8
#define TCPS_FIN_WAIT_2		9
#define TCPS_TIME_WAIT		10

/*
 * The options both ends agreed on, in tcpi_options (FreeBSD's bits).
 *
 * Values referenced: FreeBSD 15.0-RELEASE sys/netinet/tcp.h (TCPI_OPT_*).
 */
#define TCPI_OPT_TIMESTAMPS	0x01
#define TCPI_OPT_SACK		0x02
#define TCPI_OPT_WSCALE		0x04
#define TCPI_OPT_ECN		0x08
#define TCPI_OPT_TOE		0x10
#define TCPI_OPT_TFO		0x20
#define TCPI_OPT_ACE		0x40

/*
 * One connection, in FreeBSD's layout: its fields, their order and their
 * units, so that software written for FreeBSD's TCP_INFO reads it as it
 * is.  The fields whose names begin with two underscores are kept for the
 * layout and are 0, as on FreeBSD, except Accurate ECN's byte counts
 * (below); so are those of what this TCP does not have (TOE).
 *
 * tcpi_state is TCPS_*, tcpi_options TCPI_OPT_*.  tcpi_snd_wscale is the
 * shift of the windows the peer advertises, tcpi_rcv_wscale this end's;
 * both 0 without window scaling.  Times are in microseconds: tcpi_rto the
 * retransmission timeout as it stands (doubled by the timeouts since the
 * last round-trip sample), tcpi_last_data_recv the time since payload last
 * arrived, tcpi_rtt and tcpi_rttvar RFC 6298's smoothed round trip and its
 * variation, tcpi_rttmin the least round trip of the last five minutes.
 * Sizes and windows are in bytes: tcpi_snd_mss the payload of a segment
 * sent now and tcpi_rcv_mss the size this end's SYN offered,
 * tcpi_snd_ssthresh and tcpi_snd_cwnd the slow start threshold and the
 * congestion window, tcpi_rcv_space the window this end advertised last,
 * tcpi_snd_wnd the one the peer advertised.  Sequence numbers:
 * tcpi_snd_una, tcpi_snd_nxt (the next byte to be sent), tcpi_snd_max
 * (the most ever sent), tcpi_rcv_nxt, and tcpi_rcv_adv, the right edge of
 * the window this end advertised.  Counts since the connection was made:
 * tcpi_snd_rexmitpack segments resent, tcpi_rcv_ooopack segments received
 * out of order, tcpi_snd_zerowin zero windows sent, tcpi_total_tlp tail
 * loss probes and tcpi_total_tlp_bytes their bytes.  tcpi_rcv_numsacks is
 * the blocks of data held past a gap that this end's SACK option reports,
 * and tcpi_dupacks the duplicate acknowledgements received in a row.
 *
 * ECN (RFC 3168) and Accurate ECN (RFC 9768): tcpi_options has
 * TCPI_OPT_ECN when the ends agreed either, and TCPI_OPT_ACE too when they
 * agreed Accurate ECN.  tcpi_received_ce counts the packets received
 * marked Congestion Experienced, and tcpi_delivered_ce those the peer
 * reported marked (by its Accurate ECN counter, or under RFC 3168 by the
 * acknowledgements with ECE this end acted on, one a round trip).  Under
 * Accurate ECN the six __tcpi_*_bytes fields after them, though named as
 * FreeBSD keeps them, are filled: the payload bytes received with each ECN
 * codepoint (ECT(1), ECT(0), CE) and those the peer's Accurate ECN option
 * reported, each wrapping at 2^32 (Linux's tcpi_*_bytes).
 *
 * Values referenced: FreeBSD 15.0-RELEASE sys/netinet/tcp.h (struct tcp_info: the
 * fields' names, order, types and units).
 */
struct tcp_info {
	uint8_t tcpi_state;
	uint8_t __tcpi_ca_state;
	uint8_t __tcpi_retransmits;
	uint8_t __tcpi_probes;
	uint8_t __tcpi_backoff;
	uint8_t tcpi_options;
	uint8_t tcpi_snd_wscale : 4,
		tcpi_rcv_wscale : 4;

	uint32_t tcpi_rto;
	uint32_t __tcpi_ato;
	uint32_t tcpi_snd_mss;
	uint32_t tcpi_rcv_mss;

	uint32_t __tcpi_unacked;
	uint32_t __tcpi_sacked;
	uint32_t __tcpi_lost;
	uint32_t __tcpi_retrans;
	uint32_t __tcpi_fackets;

	uint32_t __tcpi_last_data_sent;
	uint32_t __tcpi_last_ack_sent;
	uint32_t tcpi_last_data_recv;
	uint32_t __tcpi_last_ack_recv;

	uint32_t __tcpi_pmtu;
	uint32_t __tcpi_rcv_ssthresh;
	uint32_t tcpi_rtt;
	uint32_t tcpi_rttvar;
	uint32_t tcpi_snd_ssthresh;
	uint32_t tcpi_snd_cwnd;
	uint32_t __tcpi_advmss;
	uint32_t __tcpi_reordering;

	uint32_t __tcpi_rcv_rtt;
	uint32_t tcpi_rcv_space;

	uint32_t tcpi_snd_wnd;
	uint32_t tcpi_snd_bwnd;
	uint32_t tcpi_snd_nxt;
	uint32_t tcpi_rcv_nxt;
	uint32_t tcpi_toe_tid;
	uint32_t tcpi_snd_rexmitpack;
	uint32_t tcpi_rcv_ooopack;
	uint32_t tcpi_snd_zerowin;

	uint32_t tcpi_delivered_ce;
	uint32_t tcpi_received_ce;
	uint32_t __tcpi_delivered_e1_bytes;
	uint32_t __tcpi_delivered_e0_bytes;
	uint32_t __tcpi_delivered_ce_bytes;
	uint32_t __tcpi_received_e1_bytes;
	uint32_t __tcpi_received_e0_bytes;
	uint32_t __tcpi_received_ce_bytes;

	uint32_t tcpi_total_tlp;
	uint64_t tcpi_total_tlp_bytes;

	uint32_t tcpi_snd_una;
	uint32_t tcpi_snd_max;
	uint32_t tcpi_rcv_numsacks;
	uint32_t tcpi_rcv_adv;
	uint32_t tcpi_dupacks;
	uint32_t tcpi_rttmin;

	uint32_t __tcpi_pad[14];
};

/* The size is part of the ABI, so a change that moves a field fails to compile. */
_Static_assert(sizeof(struct tcp_info) == 256U,
    "struct tcp_info ABI must be identical on ILP32 and LP64");

#ifdef __cplusplus
}
#endif

#endif
