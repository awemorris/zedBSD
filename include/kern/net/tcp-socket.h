/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * TCP socket
 */

#ifndef KERN_KERN_NET_TCP_SOCKET_H
#define KERN_KERN_NET_TCP_SOCKET_H

#include "kern/net/inet-socket.h"
#include "kern/net/tcp-bbr.h"

enum tcp_state {
	TCP_CLOSED,
	TCP_LISTEN,
	TCP_SYN_SENT,
	TCP_SYN_RECEIVED,
	TCP_ESTABLISHED,
	TCP_FIN_WAIT_1,
	TCP_FIN_WAIT_2,
	TCP_CLOSE_WAIT,
	TCP_LAST_ACK,
	TCP_TIME_WAIT,
	/*
	 * Both ends closed at once (RFC 9293 section 3.6): the peer's FIN came
	 * before it acknowledged this end's, which TIME_WAIT then waits for.
	 * Last, so the values net.tcpstats reports for the others stay.
	 */
	TCP_CLOSING
};

/*
 * How many segments may be outstanding at once, and one of them.
 *
 * A connection's ring of queued segments starts with TCP_SEND_QUEUE_START
 * entries and may grow, doubling, up to TCP_SEND_QUEUE_MAX; the congestion
 * window and the peer's advertised window narrow what it opens further
 * whenever they are smaller.  Each queued segment keeps a copy of its
 * payload in a packet of the shared pool, so the 64-bit machines, whose
 * pool is large, start with 768 (1.1 MB in segments of 1460 bytes) and
 * grow while the send buffer (grown with the congestion window) holds more
 * than the ring does in full segments and the pool has the room (tcp.c's
 * tcp_send_ring_grow), up to more than the largest window their receive
 * side grows to (4096 segments, 6 MB, against 4 MB); the 32-bit boards
 * keep a few and do not grow.
 * When a link carries a transfer each way at once, each direction's
 * acknowledgements wait behind the other's data, so the two share one
 * round trip and divide the link as their windows stand to each other: a
 * ring smaller than the window this end offers the peer would leave this
 * end's sending that share of the link.
 */
#if defined(HAL_ARCH_X86_64) || defined(HAL_ARCH_ARM64) || \
    defined(HAL_ARCH_RISCV64)
#ifndef CONFIG_TCP_SEND_QUEUE_START
#define CONFIG_TCP_SEND_QUEUE_START 768
#endif
#ifndef CONFIG_TCP_SEND_QUEUE_MAX
#define CONFIG_TCP_SEND_QUEUE_MAX 4096
#endif
#else
#ifndef CONFIG_TCP_SEND_QUEUE_START
#define CONFIG_TCP_SEND_QUEUE_START 8
#endif
#ifndef CONFIG_TCP_SEND_QUEUE_MAX
#define CONFIG_TCP_SEND_QUEUE_MAX 8
#endif
#endif
#define TCP_SEND_QUEUE_START ((unsigned)CONFIG_TCP_SEND_QUEUE_START)
#define TCP_SEND_QUEUE_MAX ((unsigned)CONFIG_TCP_SEND_QUEUE_MAX)

/*
 * A test image's kernel (CONFIG_TCP_TEST_LOSS) has TCP drop its own
 * segments by the rule net.tcp.test_loss sets, to test loss recovery where
 * the network loses nothing; any other kernel has no such code.
 */
#ifndef CONFIG_TCP_TEST_LOSS
#define CONFIG_TCP_TEST_LOSS 0
#endif

/* Where the Eifel detection of a needless resend stands (tcp_socket.eifel_state). */
#define TCP_EIFEL_NONE	0U
#define TCP_EIFEL_ARMED	1U
#define TCP_EIFEL_SENT	2U

/* The loss detection timers a connection arms one at a time (loss_timer): none, the tail loss probe, RACK's reordering timer. */
#define TCP_LOSS_TIMER_NONE	0U
#define TCP_LOSS_TIMER_TLP	1U
#define TCP_LOSS_TIMER_RACK	2U

/*
 * HyStart++'s states of the first slow start (RFC 9406): watching the
 * round trip in slow start, in Conservative Slow Start, or done (a loss,
 * or the end of Conservative Slow Start, ended the first slow start).
 */
#define TCP_HYSTART_SLOW_START	0U
#define TCP_HYSTART_CSS		1U
#define TCP_HYSTART_DONE	2U

/*
 * The congestion controls a connection may use: RFC 5681's (NewReno, RFC
 * 6582), CUBIC (RFC 9438), and BBR (version 3, tcp-bbr.c).
 */
#define TCP_CC_RENO	0U
#define TCP_CC_CUBIC	1U
#define TCP_CC_BBR	2U

/*
 * What ECN a connection's ends agreed (ecn_on): none, RFC 3168's, or
 * Accurate ECN (RFC 9768); the values net.tcpstats gives
 * (TCP_STATS_ECN_*).
 */
#define TCP_ECN_STATE_NONE	0U
#define TCP_ECN_STATE_CLASSIC	1U
#define TCP_ECN_STATE_ACCURATE	2U

/*
 * How many segments that came ahead of a gap a connection keeps until the
 * gap is filled (BUG-222).  On the 64-bit machines it is the whole receive
 * window (tcp.c's TCP_RECEIVE_PACKETS, 128 segments: the 64 KB window in
 * segments as small as 512 bytes): a segment dropped for
 * want of room is one the sender (without SACK) resends a round trip
 * after the one before it, and with the window queued in the USB adapter a
 * round trip is tens of milliseconds (T1-516: a 2 % loss fell to a tenth
 * of the speed).  The window counts only the receive queue's free slots,
 * so the queue and the segments kept ahead stay within about one window
 * of packets together.  The 32-bit boards keep a few (tcp.c).
 * CONFIG_TCP_REORDER_MAX sets another (a build that measures longer round
 * trips, with CONFIG_TCP_RECEIVE_PACKETS).
 */
#if defined(CONFIG_TCP_REORDER_MAX)
#define TCP_REORDER_MAX ((unsigned)CONFIG_TCP_REORDER_MAX)
#elif defined(HAL_ARCH_X86_64) || defined(HAL_ARCH_ARM64) || \
    defined(HAL_ARCH_RISCV64)
#define TCP_REORDER_MAX 128U
#else
#define TCP_REORDER_MAX 16U
#endif

/*
 * One segment in the send ring: its copy, where it lies in the sequence
 * space, its TCP flags, whether it went out as a probe of a window that
 * could not take it (set when it is marked sent), and whether
 * it has never been handed to the device (fresh: a short last segment
 * that Nagle's algorithm holds takes the next write's bytes), and whether
 * it was made unsent again after it went (rewound: by a timeout's
 * go-back-N or a Packet Too Big; its next sending is a resend, counted so
 * and never timed).  The
 * payload is length bytes at payload_offset in the copy's storage: the
 * copy itself carries the segment's first transmission, which pushes the
 * headers in front of the payload, so its data pointer is not the
 * payload's afterwards; the payload's bytes never change.
 */
struct tcp_pending {
	struct packet_buf *packet;
	uint32_t sequence;
	uint32_t advance;
	uint16_t length;
	uint16_t payload_offset;
	uint8_t flags;
	uint8_t probe;
	uint8_t fresh;
	uint8_t rewound;
	/*
	 * With SACK (RFC 6675): the peer reported the whole payload held
	 * (sacked), and the segment was sent again within the recovery that
	 * now runs (resent), by a fast retransmit, a partial acknowledgement
	 * or a hole the SACK blocks showed.
	 */
	uint8_t sacked;
	uint8_t resent;
	/*
	 * The order of that resend among the connection's (resend_serial): a
	 * later resend the peer reports held while this one is not says this
	 * one was lost too.
	 */
	uint16_t resend_order;
	/*
	 * The segment went more than once, by any resend (Karn's rule: its
	 * acknowledgement gives no round-trip sample), and when it last went,
	 * on the TCP clock in microseconds modulo 2^32 (tcp.c's tcp_now_us).
	 */
	uint8_t retransmitted;
	/*
	 * The loss detection (the SACK scoreboard's IsLost or RACK) found the
	 * segment lost: a recovery sends it again (once, until it is found
	 * lost again).
	 */
	uint8_t lost;
	uint32_t sent_us;
	/*
	 * The connection's send number the segment took when it last went
	 * (tcp_socket's send_order after the increment): of two segments sent
	 * at the same microsecond, the smaller went first, whatever their
	 * sequence numbers (a resend has the lower sequence and goes later).
	 */
	uint32_t tx_order;
	/*
	 * What the delivery rate estimation takes when the segment last went
	 * (draft-ietf-ccwg-bbr section 4.1.2, P.*): the data delivered then
	 * (rs_delivered, C.delivered), when the last delivery before it came
	 * (rs_delivered_us) and when the first segment of the flight it
	 * belongs to went (rs_first_sent_us), both on the TCP clock in
	 * microseconds; the data in flight with it (rs_in_flight) and marked
	 * lost (rs_lost, C.lost modulo 2^32) then; and whether the sending was
	 * application-limited (rs_app_limited).
	 */
	uint64_t rs_delivered;
	uint32_t rs_delivered_us;
	uint32_t rs_first_sent_us;
	uint32_t rs_in_flight;
	uint32_t rs_lost;
	uint8_t rs_app_limited;
	/*
	 * The offset in the payload of the first byte of a tail that the
	 * device or the pool refused on the entry's latest sending, which
	 * went in pieces after the segment size was lowered below its length
	 * (0: no tail is owed).  The output retry sends the bytes from there
	 * (send_owed says some entry owes one).
	 */
	uint16_t owed_offset;
};

/*
 * What one connection has done since its socket was created, which
 * net.tcpstats reports (ws220-p001) to follow a transfer's control over
 * time.  Each count only grows, and is moved and read under the socket
 * lock, so a reader sees the counts of one moment.  The meaning of each is
 * that of the field of the same name in struct tcp_stats_entry
 * (<uapi/sysctl.h>).
 */
struct tcp_counters {
	uint64_t segments_out;
	uint64_t segments_in;
	uint64_t data_segments_out;
	uint64_t data_bytes_out;
	uint64_t data_bytes_in;
	uint64_t retransmit_segments;
	uint64_t retransmit_bytes;
	uint64_t immediate_resends;
	uint64_t send_refused;
	uint64_t send_buffer_sleeps;
	uint64_t segment_send_failures;
	uint64_t acks_in;
	uint64_t duplicate_acks_in;
	uint64_t acks_outside;
	uint64_t zero_windows_in;
	uint64_t zero_windows_out;
	uint64_t window_updates_out;
	uint64_t old_segments_in;
	uint64_t out_of_order_in;
	uint64_t out_of_order_kept;
	uint64_t receive_refused;
	uint64_t fast_retransmits;
	uint64_t tlp_probes;
	uint64_t tlp_repairs;
	uint64_t rack_lost;
	uint64_t sack_recoveries;
	uint64_t undo_events;
	uint64_t spurious_rtos;
	uint64_t dsacks_in;
	uint64_t hystart_exits;
	uint64_t pacing_waits;
	uint64_t paws_drops;
	uint64_t pmtu_changes;
	/* The bytes of the tail loss probes sent (TCP_INFO's tcpi_total_tlp_bytes; not in net.tcpstats). */
	uint64_t tlp_bytes;
	/*
	 * ECN: packets received marked Congestion Experienced (ce_in); the
	 * packets the peer reported marked (ce_delivered: by the Accurate ECN
	 * counter, or one for each acknowledgement with ECE this end reacted
	 * to under RFC 3168); segments sent with CWR (cwr_out); and window
	 * cuts for those reports (ecn_cuts).
	 */
	uint64_t ce_in;
	uint64_t ce_delivered;
	uint64_t cwr_out;
	uint64_t ecn_cuts;
	/*
	 * On a listener: SYN cookies sent, cookies that came back valid and
	 * made a connection, and those refused (forged, too old, or met a
	 * full accept queue).  On a connection: Fast Open cookies sent (a
	 * server's SYN-ACK), SYN data taken (a server's child, a client whose
	 * SYN data the peer acknowledged), and Fast Open attempts that fell
	 * back to a plain handshake.
	 */
	uint64_t syncookies_sent;
	uint64_t syncookies_accepted;
	uint64_t syncookies_refused;
	uint64_t fastopen_cookies_sent;
	uint64_t fastopen_data_accepted;
	uint64_t fastopen_fallbacks;
	/*
	 * TSO packets handed to the device (each several segments), and the
	 * received segments that GRO merged onto the one before them.
	 */
	uint64_t tso_frames;
	uint64_t gro_merges;
};

struct tcp_socket {
	struct inet_socket inet;
	enum tcp_state state;
	uint32_t send_next;
	uint32_t send_unacknowledged;
	uint32_t receive_next;
	uint32_t connect_generation;
	uint32_t active_connect_generation;
	uint64_t connect_wait_deadline;
	/*
	 * The peer's window in bytes, scaled by its window scale (RFC 7323)
	 * when both ends offered the option in their SYNs: wscale_offered
	 * says this end's SYN carries it (an active open always, a passive
	 * one when the peer's SYN did), peer_wscale is the peer's shift, and
	 * wscale_on says both offered it.  This end's own shift, which its SYN
	 * offers, scales the windows it advertises once wscale_on is set.
	 */
	uint32_t peer_window;
	uint8_t peer_wscale;
	uint8_t wscale_offered;
	uint8_t wscale_on;
	uint8_t receive_wscale;
	/*
	 * Selective acknowledgements (RFC 2018): sack_offered says this end's
	 * SYN carries SACK-Permitted (an active open always, a passive one when
	 * the peer's SYN did), and sack_on that both ends offered it.
	 */
	uint8_t sack_offered;
	uint8_t sack_on;
	/*
	 * Timestamps (RFC 7323): ts_offered says this end's SYN carries the
	 * option (an active open while net.tcp.timestamps is on, a passive one
	 * when the peer's SYN did too), and ts_on that both ends offered it,
	 * after which every segment but a reset carries it.  The TSval this
	 * end sends is the millisecond clock plus ts_offset, a value of the
	 * four-tuple (section 7.1); ts_recent is the peer's TSval to echo,
	 * taken at ts_recent_ticks (PAWS no longer trusts one 24 days old).
	 * ts_last_sent is the latest TSval stamped: a segment never carries
	 * an earlier one (section 5.4), whichever processor's clock stamps it.
	 */
	uint8_t ts_offered;
	uint8_t ts_on;
	uint32_t ts_offset;
	atomic_uint_t ts_last_sent;
	uint32_t ts_recent;
	uint64_t ts_recent_ticks;
	/* The order the next resend of a loss takes (tcp_pending.resend_order). */
	uint16_t resend_serial;
	/*
	 * The sequence and acknowledgement numbers of the segment peer_window
	 * was last taken from (RFC 9293's SND.WL1 and SND.WL2).  A segment
	 * older than that one, by these two numbers, does not set the window
	 * again, so an acknowledgement overtaken on the way cannot replace the
	 * window with one the peer has already replaced itself.
	 */
	uint32_t send_window_sequence;
	uint32_t send_window_acknowledgement;
	/*
	 * The window last put in a segment, in bytes (the field scaled back by
	 * this end's shift); a read that opens it says so.
	 */
	uint32_t advertised_window;
	/*
	 * The right edge of the window last put in a segment (receive_next
	 * then, and that window), once one went (receive_edge_set): a window
	 * that opens it by less than min(half the buffer, a segment) keeps it
	 * where it was, the receiver's silly window avoidance.
	 */
	uint32_t receive_edge;
	uint8_t receive_edge_set;
	/*
	 * The maximum segment size the peer's SYN offered (0: it offered none),
	 * and the largest payload this end puts in a segment: the smaller of
	 * that offer (536, or 1220 over IPv6, without one) and what the route's
	 * interface carries, set when the connection is established.
	 */
	uint32_t peer_mss;
	uint32_t send_mss;
	/*
	 * The maximum segment size this end's SYN offered (0 before one went):
	 * what the route's interface carries, which the receive window and its
	 * updates count in.
	 */
	uint32_t receive_mss;
	/*
	 * The size of the data segments the peer sends, as measured from what
	 * arrived (0 before any was measured), and the payload length of the
	 * segment before: what the receiver's silly window avoidance steps by.
	 * Written under the socket lock; the output path reads the first
	 * without it, as it reads the window.
	 */
	uint32_t receive_segment;
	uint32_t receive_segment_last;
	/*
	 * TCP_MAXSEG's cap on both (0: none set), which tcp_path_mss applies
	 * as it applies the path's.  Written under the socket lock with a
	 * release store, read with an acquire load by tcp_path_mss, which
	 * runs without the lock (the route lookups must not be taken under it).
	 */
	atomic_uint_t user_mss;
	/*
	 * When payload last arrived in order (sched_ticks; 0 before any), for
	 * TCP_INFO's tcpi_last_data_recv.
	 */
	uint64_t last_data_in_ticks;
	/*
	 * The receive buffer's automatic sizing (dynamic right-sizing).
	 * receive_auto says the buffer grows by itself as the transfer asks
	 * (cleared for good once SO_RCVBUF sets one), and receive_extra_packets
	 * is how many packets beyond the default its queue took from the
	 * system's budget, which the socket gives back when it closes.  A
	 * measurement runs while receive_tune_on is set: it began with
	 * receive_next at receive_tune_base, at receive_tune_start_us, and
	 * ends when receive_next passes receive_tune_mark, the right edge of
	 * the window when it began.  receive_rtt_us is the round trip as this
	 * end sees it receiving (0: none measured).  All moved under the
	 * socket lock.
	 */
	uint8_t receive_auto;
	uint8_t receive_tune_on;
	unsigned receive_extra_packets;
	uint32_t receive_tune_mark;
	uint32_t receive_tune_base;
	uint64_t receive_tune_start_us;
	uint32_t receive_rtt_us;
	/*
	 * The send buffer's automatic sizing: while send_auto is set (cleared
	 * for good once SO_SNDBUF sets a buffer), the buffer grows with the
	 * congestion window to twice it, as Linux's tcp_wmem, up to what the
	 * largest ring holds.  send_auto_bytes is what it grew to (0 before),
	 * in force where it is more than the socket's send_hiwat_bytes.  Moved
	 * under the socket lock.
	 */
	uint8_t send_auto;
	size_t send_auto_bytes;
	/*
	 * The congestion control of RFC 5681 in bytes: the congestion window
	 * (RFC 6928's ten segments to start), the slow start threshold, and
	 * the bytes acknowledged towards the next segment of growth in
	 * congestion avoidance.  What is in flight stays within the smaller of
	 * the congestion window and the peer's window.
	 */
	uint32_t cwnd;
	uint32_t ssthresh;
	uint32_t cwnd_acked;
	/*
	 * Whether the congestion window is what limits the sending (RFC 7661),
	 * over a window of data: one ends when the acknowledgements reach
	 * cwnd_usage_end, the end of what was sent when it began.
	 * cwnd_limited says a sending in it ended with the window full (no
	 * room for another segment, or a queued one held back);
	 * cwnd_max_flight is the most sent and not acknowledged (the bytes
	 * handed to the device, SACKed ones too, not those queued behind
	 * them) at the end of a sending in it.  Reno and CUBIC grow the window
	 * only while it is limited, or in slow start while it is less than
	 * twice cwnd_max_flight; BBR takes cwnd_limited into its model.
	 */
	uint32_t cwnd_usage_end;
	uint32_t cwnd_max_flight;
	unsigned cwnd_limited;
	/*
	 * The congestion control that grows and cuts the window (TCP_CC_*),
	 * and whether TCP_CONGESTION chose it (cc_chosen): a listener's
	 * children take a chosen one, and the system's default otherwise
	 * (net.tcp.congestion when the SYN came), as Linux's do.
	 */
	unsigned cc;
	unsigned cc_chosen;
	/*
	 * CUBIC's state (RFC 9438), in bytes and milliseconds: the window
	 * before the last loss (W_max) and the window then (cwnd_prior); the
	 * epoch of congestion avoidance, while cubic_epoch_started, with its
	 * start, the window function's origin and K, and the estimate of
	 * Reno's window (W_est); when the window began to go unused within
	 * the epoch (cubic_limited_since_ms, 0 while it is used), which
	 * moves the epoch on by that time; the remainders the integer growth
	 * of W_est and of the window carry; and cubic_after_timeout, set by a
	 * timeout for the next epoch outside a recovery to start at the
	 * window it finds (K = 0).
	 */
	uint32_t cubic_w_max;
	uint32_t cubic_cwnd_prior;
	uint32_t cubic_origin;
	uint32_t cubic_k_ms;
	uint32_t cubic_w_est;
	uint32_t cubic_est_rem;
	uint32_t cubic_grow_rem;
	uint64_t cubic_epoch_ms;
	uint64_t cubic_limited_since_ms;
	unsigned cubic_epoch_started;
	unsigned cubic_after_timeout;
	/*
	 * HyStart++ (RFC 9406) in the slow start before the first loss, for
	 * Reno and CUBIC alike.  hs_state is TCP_HYSTART_*.  A round runs until
	 * the acknowledgements reach hs_round_end, the end of what was sent
	 * when it began (hs_round_set once one has begun); hs_cur_min_us is
	 * the least round-trip sample of the first hs_samples of this round
	 * (UINT32_MAX: none), hs_last_min_us that of the round before.  In
	 * Conservative Slow Start, hs_css_base_us is the round trip that
	 * started it, hs_css_rounds the rounds it has lasted, and hs_css_rem
	 * the growth a quarter of the acknowledged bytes leaves over.
	 */
	unsigned hs_state;
	unsigned hs_round_set;
	unsigned hs_samples;
	unsigned hs_css_rounds;
	uint32_t hs_round_end;
	uint32_t hs_cur_min_us;
	uint32_t hs_last_min_us;
	uint32_t hs_css_base_us;
	uint32_t hs_css_rem;
	/*
	 * The tick the last data segment went for the first time (0: none
	 * yet), from which a connection that sat idle longer than its timeout
	 * starts again from the initial window (RFC 5681 section 4.1).
	 */
	uint64_t last_send_ticks;
	/*
	 * Pacing (net.tcp.pacing): with pace_set, pace_next_us is when, on
	 * the TCP clock modulo 2^32, the sending has caught up with its rate;
	 * a segment goes while that is no more than a quantum ahead of now.
	 */
	unsigned pace_set;
	uint32_t pace_next_us;
	/*
	 * Delayed acknowledgements (RFC 1122 4.2.3.2, RFC 5681 4.2): the
	 * in-order segments received since this end last sent anything, which
	 * the second of them acknowledges at once; one alone is acknowledged
	 * when the network worker has taken every segment that had arrived
	 * (tcp_ack_flush).  ack_listed says the connection is on that list,
	 * linked by ack_next, with a reference the flush drops.
	 */
	unsigned ack_owed;
	unsigned ack_listed;
	struct tcp_socket *ack_next;
	/*
	 * The way the connection's IPv4 segments go, as the last route lookup
	 * found it: its source address and next hop, through the interface
	 * the connection is bound to (inet.ifindex), valid while route_cached
	 * is set and route_generation() still returns route_generation_seen.
	 * A peer that is one of this host's own addresses is never kept (its
	 * segments go round the loopback device).  Guarded by the socket lock.
	 */
	unsigned route_cached;
	unsigned long route_generation_seen;
	uint32_t route_source;
	uint32_t route_next_hop;
	/*
	 * What the interface of that way takes of TSO, kept with it (valid
	 * under route_cached and route_generation_seen too): the largest TSO
	 * packet, headers included, and the most segments in one (0: no TSO,
	 * as for an IPv6 way), and whether it keeps CWR on the first segment
	 * (NET_DEVICE_CAP_TSO_ECN).
	 */
	uint32_t route_tso_bytes;
	uint32_t route_tso_segments;
	unsigned route_tso_ecn;
	/*
	 * The same for IPv6 segments, under route_cached and
	 * route_generation_seen too: the interface the route goes out of
	 * (route_ifindex), its next hop, the interface's hop limit and the
	 * path's MTU; the source is inet.local6, which the first segment
	 * fixed.
	 */
	unsigned route_ifindex;
	struct in6_addr route_next_hop6;
	unsigned route_hop_limit;
	unsigned route_mtu;
	/*
	 * Segments queued and not yet acknowledged, oldest first.  Several
	 * may be in flight at once, bounded by the peer's advertised window
	 * and by the size of this ring; each keeps a copy of its payload so
	 * it can be sent again.  The deadline and the attempt count belong to
	 * the oldest entry, which is the one a timeout resends.
	 *
	 * The last send_unsent entries have not been handed to the device yet
	 * (ws220-p003): the device or the packet pool refused them, or a
	 * refused one came before them.  They go out in order, oldest first,
	 * through the output retry below, never through the retransmission
	 * timer, which the first sent entry starts.  So three positions follow
	 * a connection: send_unacknowledged; the end of what was sent (the
	 * first unsent entry's sequence, or send_next with none: RFC 9293's
	 * SND.NXT); and send_next, the end of what was queued, which the next
	 * segment takes.  Unlike BSD's snd_max, send_next is never behind
	 * what was sent.
	 *
	 * The ring is send_capacity entries allocated apart from the socket
	 * (TCP_SEND_QUEUE_START when it is made); a growth replaces it, under
	 * the socket lock, by a larger one holding the same entries from its
	 * first, so a pointer to an entry is good only while the lock is held.
	 */
	struct tcp_pending *send_queue;
	unsigned send_capacity;
	unsigned send_first;
	unsigned send_count;
	unsigned send_unsent;
	/* The ring's copies that are jumbo packets (within TCP_SEND_JUMBO_MAX). */
	unsigned send_jumbo;
	/*
	 * The payload bytes of the ring's entries, which the socket's send
	 * buffer (SO_SNDBUF, send_hiwat_bytes) bounds: a data segment joins
	 * the ring while they stay within it, or the ring has no data.
	 */
	size_t send_bytes;
	/*
	 * Nagle's algorithm as Minshall changed it (and Linux has it): the
	 * end of the last data segment shorter than send_mss handed to the
	 * device, while send_small_outstanding says it is not yet
	 * acknowledged or reported held.  Only then is a short last entry
	 * held back.
	 */
	uint32_t send_small_end;
	unsigned send_small_outstanding;
	/*
	 * The end of the most ever handed to the device (BSD's snd_max): a
	 * timeout's go-back-N or a Packet Too Big makes entries unsent again
	 * that the peer may have had all along, and its acknowledgement of
	 * them, up to here, is taken.
	 */
	uint32_t send_max;
	/*
	 * Set while one thread hands unsent entries to the device with the
	 * socket lock released; another that queues meanwhile leaves its
	 * entry unsent for that one to send, so entries go out in order.
	 * Only the thread that set it moves the end of what was sent.
	 */
	unsigned send_flushing;
	/*
	 * Set while some sent entry may owe the tail of its latest sending
	 * (struct tcp_pending's owed_offset): the output retry has those bytes
	 * to send before the unsent entries.
	 */
	unsigned send_owed;
	/*
	 * The black hole fallback's count: blackhole_sequence is the oldest
	 * unacknowledged byte the count is for, and blackhole_resends how
	 * many times the timer resent from there and the device took the
	 * resend.  An acknowledgement that moves SND.UNA starts the count
	 * over.
	 */
	uint32_t blackhole_sequence;
	unsigned blackhole_resends;
	/*
	 * Held by whichever thread builds a segment of the connection and
	 * hands it to the device (tcp_output_segment), so that segments reach
	 * the device in the order their headers were written: the writer's
	 * new data, the network worker's acknowledgements and resends, and
	 * the reader's window updates never pass one another, and no TSval
	 * or acknowledgement goes out ahead of an earlier one.  Taken with no
	 * socket lock held; the socket lock nests inside it.
	 */
	struct mutex output_lock;
	/*
	 * TCP Small Queues: the bytes of this connection's segments that a
	 * device reporting its completions (NET_DEVICE_CAP_TX_DONE) holds
	 * and has not given back (TCP_TSQ_BYTES), with TCP_TSQ_THROTTLED
	 * while new data waits for one to come back and TCP_TSQ_DEAD once the
	 * socket is closed and waits for the last.  One word, so that the
	 * completion takes its bytes and the throttle in one atomic step, and
	 * the connection's memory is freed only when no byte is left.
	 */
	atomic_uint_t tsq_state;
	/*
	 * TCP Small Queues' bound by the device's own room: 0 until a device
	 * reporting its completions refused a data segment of the connection
	 * for a full queue, then half of what the devices held of the
	 * connection at that refusal, set at tsq_ceiling_since (ticks), from
	 * which it grows by a segment a round trip.  Guarded by the socket
	 * lock.
	 */
	uint32_t tsq_ceiling;
	uint64_t tsq_ceiling_since;
	/*
	 * TCP Small Queues: the shift of the pacing rate for the device the
	 * connection's last counted segment went through (tcp_tsq_rate_shift),
	 * 0 before any.  Written without the socket lock, read under it; a
	 * stale value only gives the other device's share for a segment.
	 */
	volatile unsigned tsq_rate_shift;
	/*
	 * Pure acknowledgements the device or the pool refused, which the
	 * output retry sends again, and the receive_next of the last one
	 * refused: while it stands they are duplicates, each of which the
	 * peer counts towards its fast retransmit; once it has moved, one
	 * acknowledgement says all of them.
	 */
	unsigned ack_pending;
	uint32_t ack_pending_receive_next;
	/*
	 * When the output retry runs for the unsent entries and the pending
	 * acknowledgements: on the network worker's next pass after a full
	 * device refused them (the device's transmit completion runs a pass),
	 * and at the deadline in any case.  Both are 0 while nothing waits.
	 */
	unsigned output_retry_on_pass;
	uint64_t output_retry_deadline;
	uint64_t retransmit_deadline;
	unsigned retransmit_count;
	/*
	 * The tick the retransmission timer first found the oldest segment
	 * unacknowledged since the peer last answered, or 0 while no timeout
	 * has run since then.  The attempt is given up once the timer has
	 * gone on resending for RFC 1122's R2 from that tick; an
	 * acknowledgement of any kind sets it back to 0, so a peer that
	 * answers is never given up.
	 */
	uint64_t retransmit_since;
	/*
	 * Set when the device or the pool refused the timer's last resend of
	 * the oldest segment, so a resend refused again is tried after
	 * TCP_SEND_RETRY_MS rather than the next tick (ws220-p003 review-1
	 * M2); 0 again once a resend goes or the timer starts over.
	 */
	unsigned retransmit_refused;
	/*
	 * The round-trip time estimate of RFC 6298 (ws220-p004): how many
	 * samples have been taken (0: none, so the next is the first of
	 * section 2.2), the smoothed round-trip time and its variation in
	 * microseconds, and the retransmission timeout, in clock ticks before
	 * any backoff (0 stands for the initial second; a handshake whose SYN
	 * timed out sets three seconds, section 5.7).
	 *
	 * rto_backoff is how many times that timeout is doubled: one more for
	 * each timeout that really expired, back to 0 only with a valid sample
	 * (Karn's rule, RFC 6298 section 5 note).  retransmit_count above, the
	 * resends of the oldest segment, is a different count (an immediate
	 * resend adds to it, and an acknowledgement that moves sets it back).
	 * retransmit_immediate marks a deadline set to now for an immediate
	 * resend (recovery, a reopened window), which does not double.
	 *
	 * Every acknowledgement that retires segments none of which went more
	 * than once gives a sample: the time since the oldest of them went
	 * (struct tcp_pending's sent_us), in microseconds, as Linux takes it.
	 * syn_timed_out is set when the timer resent the SYN (or SYN-ACK), or
	 * a repeated SYN had the SYN-ACK sent again: the handshake then gives
	 * no sample and the data starts with three seconds.
	 */
	uint32_t rtt_samples;
	uint32_t srtt_us;
	uint32_t rttvar_us;
	uint64_t rto;
	unsigned rto_backoff;
	unsigned retransmit_immediate;
	unsigned syn_timed_out;
	/*
	 * The loss detection timer (RFC 8985): loss_deadline is when it fires
	 * (0: not armed) and loss_timer which timer it is (TCP_LOSS_TIMER_*,
	 * the tail loss probe's timeout or RACK's reordering timer; one at a
	 * time, apart from the retransmission timeout).  tlp_out says a probe
	 * went and its outcome is not known yet: tlp_high is the end of what
	 * was sent when it went, and tlp_start and tlp_end the data it sent
	 * again.  tlp_refused says the last probe the device or the pool refused
	 * is being tried again (its retry is timed in loss_deadline), so that a
	 * second refusal waits longer; a probe timed afresh clears it.
	 */
	uint64_t loss_deadline;
	unsigned loss_timer;
	uint32_t tlp_high;
	uint32_t tlp_start;
	uint32_t tlp_end;
	unsigned tlp_out;
	unsigned tlp_refused;
	/*
	 * RACK (RFC 8985 section 6), with SACK.  rack_xmit_us and rack_end are
	 * the send time and end of the most recently sent segment the peer has
	 * delivered (RACK.xmit_ts, RACK.end_seq; rack_valid once there is
	 * one), rack_rtt_us its round trip (RACK.rtt), rack_min_rtt_us the
	 * least round trip of the last five minutes (since rack_min_rtt_tick),
	 * and rack_fack the highest end delivered.  rack_reordering_seen says
	 * a segment was delivered below rack_fack without being resent;
	 * rack_reo_wnd_mult and rack_reo_wnd_persist grow and keep the
	 * reordering window for D-SACKs, at most one step a round (until
	 * SND.UNA passes rack_dsack_round, while rack_dsack_round_set).
	 *
	 * delivered_* note, for one acknowledgement being taken, the most
	 * recently sent segment it delivered (cumulatively or by SACK): when
	 * it went, its end, whether it went more than once, and whether any
	 * segment it delivered was a reordering.
	 *
	 * send_order counts the connection's sendings, one more for each
	 * (tx_order of the segment sent); delivered_order and rack_order are
	 * the send number of the delivered_* segment and of RACK.xmit_ts's.
	 * They settle which of two segments went later when both went at the
	 * same microsecond.  The comparison is the sign of the difference
	 * modulo 2^32.
	 */
	uint32_t send_order;
	uint32_t delivered_order;
	uint32_t rack_order;
	uint32_t rack_xmit_us;
	uint32_t rack_end;
	uint32_t rack_rtt_us;
	uint32_t rack_min_rtt_us;
	uint64_t rack_min_rtt_tick;
	uint32_t rack_fack;
	uint32_t rack_dsack_round;
	unsigned rack_valid;
	unsigned rack_reordering_seen;
	unsigned rack_reo_wnd_mult;
	unsigned rack_reo_wnd_persist;
	unsigned rack_dsack_round_set;
	uint32_t delivered_xmit_us;
	uint32_t delivered_end;
	unsigned delivered_valid;
	unsigned delivered_retransmitted;
	unsigned delivered_reordered;
	/*
	 * Limited Transmit (RFC 3042): the bytes beyond the congestion window
	 * the first and second duplicate acknowledgements let new data take,
	 * outside a recovery; 0 again when an acknowledgement moves or a
	 * recovery starts.
	 */
	uint32_t limited_transmit;
	/*
	 * Proportional Rate Reduction (RFC 6937, PRR-SSRB) in a fast recovery
	 * with SACK (prr_on): the flight when it started (RecoverFS), the
	 * bytes the peer has delivered since and the bytes sent since, and
	 * prr_pipe, the bytes in the network after the last acknowledgement
	 * plus what went since (the window the output compares against).  cwnd
	 * less prr_pipe is what was allowed and has not gone, which the next
	 * acknowledgement keeps.
	 */
	unsigned prr_on;
	/* The bytes of the segments sent that the peer has SACKed (kept with the marks). */
	uint32_t sacked_bytes;
	uint32_t prr_recover_fs;
	uint32_t prr_delivered;
	uint32_t prr_out;
	uint32_t prr_pipe;
	/*
	 * The undo of a window cut that needless resends caused (RFC 3708,
	 * Linux's undo_retrans): the window and threshold before the cut,
	 * SND.UNA when it was made (undo_marker), the resends since
	 * (undo_resent) and those no D-SACK has yet shown needless
	 * (undo_retrans); undo_on while a cut may still be undone.
	 */
	unsigned undo_on;
	uint32_t undo_cwnd;
	uint32_t undo_ssthresh;
	uint32_t undo_marker;
	unsigned undo_resent;
	unsigned undo_retrans;
	/*
	 * F-RTO (RFC 5682) after a timeout: frto_state 1 waits for the first
	 * acknowledgement after the resend, 2 for the second after two new
	 * segments went (frto_allow, the bytes beyond the window they may
	 * take); frto_recover is the end of what was sent at the timeout and
	 * frto_resent_end the end of the segment the timeout resent.
	 */
	unsigned frto_state;
	uint32_t frto_recover;
	uint32_t frto_resent_end;
	uint32_t frto_allow;
	/*
	 * Eifel detection (RFC 3522) with timestamps: eifel_state 1 waits for
	 * the first resend of a cut that may be undone, 2 for the
	 * acknowledgement of that resend (the segment ending at eifel_end),
	 * which went with a TSval of eifel_ts or later; an acknowledgement
	 * echoing an earlier one answers the segment sent before it, so the
	 * resend was needless (TCP_EIFEL_*).
	 */
	unsigned eifel_state;
	uint32_t eifel_ts;
	uint32_t eifel_end;
	/*
	 * NewReno's recovery (RFC 6582, ws220-p005): duplicate_acks counts the
	 * duplicate acknowledgements in a row; the third starts a fast
	 * retransmit.  A fast retransmit or a timeout that really expired sets
	 * recover to the end of what was sent and recovery: while it lasts,
	 * each acknowledgement that moves but stops short of recover (a
	 * partial one) has the next segment resent at once, and one that
	 * reaches recover ends it.  recover means nothing outside a recovery
	 * (ws220-p005 review-1 G2: compared later it would turn false across
	 * 2 GiB).  recovery_by_timeout says a timeout started the recovery: when
	 * it ends exactly at recover, dupack_guard holds back the duplicates of
	 * that recover (the answers to the resends of a spurious timeout) until
	 * an acknowledgement goes beyond it (review-1 M1).  Duplicates count
	 * only while the oldest segment fits the window (review-1 G1): the
	 * answers to a closed window are not losses.  The loss marks a timeout
	 * clears are set again only for the resends it made lost, so the loss
	 * resends (by tcp_sack_resend with SACK, else by the timer) run in
	 * that recovery as in a fast one.
	 */
	unsigned duplicate_acks;
	uint32_t recover;
	unsigned recovery;
	unsigned recovery_by_timeout;
	unsigned dupack_guard;
	uint32_t dupack_guard_sequence;
	/*
	 * Whether new data waits for holes of the recovery not yet resent: 0
	 * for none, else what they wait for, the congestion window or a
	 * device (TCP_RESEND_WAITS_* in tcp.c), which tcp_sack_resend sets.
	 * Guarded by the socket lock.
	 */
	uint8_t resend_waits;
	/*
	 * Each resend by the timer takes the next number, which no
	 * acknowledgement sets back: a refused resend is still the last one
	 * when the number is unchanged (review-1 M4).
	 */
	unsigned retransmit_serial;
	/*
	 * The persist state of a window too small for the oldest segment
	 * (ws220-p005, as FreeBSD has it): while persist is set the timer
	 * probes the window every clamp(RTO x 2^persist_shift, 5 s, 60 s)
	 * (the doubling stops at 512), apart from the retransmission backoff;
	 * persist_shift goes back to 0 when the state is entered and left.
	 * last_receive is the tick of the last segment from the peer: a peer
	 * that stops answering is dropped after 12 probes and an idle of
	 * min(2 h, RTO x 2559), and after 60 s once this end has closed
	 * (FIN_WAIT_1, LAST_ACK).  A peer that keeps answering is kept
	 * (RFC 1122 section 4.2.2.17) unless TCP_MAXUNACKTIME is set:
	 * maxunack (ticks, 0: off; maxunack_seconds as set) drops a
	 * connection with a reset when its data has not moved since
	 * unack_since (the tick data was queued with nothing outstanding, or
	 * an acknowledgement took more than a byte; 0 with nothing
	 * outstanding).
	 */
	unsigned persist;
	unsigned persist_shift;
	uint64_t last_receive;
	uint64_t maxunack;
	unsigned maxunack_seconds;
	uint64_t unack_since;
	/*
	 * TCP_NODELAY as the caller set it (set: Nagle's algorithm holds no
	 * short segment), and the idle-probe state for SO_KEEPALIVE: when the
	 * next probe is due and how many have gone unanswered.
	 */
	unsigned nodelay;
	uint64_t keepalive_deadline;
	unsigned keepalive_probes;
	/*
	 * The idle probing of this connection: the silence before the first
	 * probe (TCP_KEEPIDLE) and the time between probes (TCP_KEEPINTVL),
	 * in ticks and in the milliseconds they were set in, and the probes
	 * that may go unanswered (TCP_KEEPCNT).  Written under the socket lock.
	 */
	uint64_t keepalive_idle;
	unsigned keepalive_idle_ms;
	uint64_t keepalive_interval;
	unsigned keepalive_interval_ms;
	unsigned keepalive_count;
	unsigned listen_backlog;
	/*
	 * On a listener, the tick its last SYN cookie went (0: none): an
	 * acknowledgement that matches no connection is checked as a cookie
	 * only within a cookie's life of it (or always under
	 * net.tcp.syncookies 2), so a forged one is not tried at every port
	 * that never sent one.
	 */
	uint64_t syncookie_last_ticks;
	/*
	 * TCP Fast Open (RFC 7413).  tfo_on says TCP_FASTOPEN is set.  A
	 * client's SYN carries the option while tfo_option is set: the
	 * tfo_cookie_length bytes of tfo_cookie (0: a request for one); a
	 * server's child's SYN-ACK carries tfo_cookie, the client's cookie
	 * made afresh.  tfo_psk (with tfo_psk_set) is a client's key shared
	 * with the server.  tfo_syn_data says the SYN carried data
	 * (a client's, in its SYN entry; a server's child took it), and
	 * tfo_early that a server's child went to the accept queue still in
	 * SYN_RECEIVED; tfo_pending that the child counts among the system's
	 * Fast Open connections not yet established (tcp.c).  tfo_mss is the
	 * segment size the client's cache gave the SYN data.  Under the socket
	 * lock.
	 */
	uint8_t tfo_on;
	uint8_t tfo_option;
	uint8_t tfo_cookie_length;
	uint8_t tfo_psk_set;
	uint8_t tfo_syn_data;
	uint8_t tfo_early;
	uint8_t tfo_pending;
	uint8_t tfo_cookie[16];
	uint8_t tfo_psk[16];
	uint32_t tfo_mss;
	unsigned half_open_count;
	unsigned accept_count;
	struct tcp_socket *listener;
	struct tcp_socket *queue_next;
	struct tcp_socket *half_open_head;
	struct tcp_socket *accept_head;
	struct tcp_socket *accept_tail;
	/*
	 * Segments that came ahead of receive_next (BUG-222): their payloads
	 * (the header pulled off), sequence numbers and lengths, ordered by
	 * sequence, kept until the gap before them is filled so that one lost
	 * segment costs the peer one resend, not the whole window.
	 */
	struct packet_buf *reorder[TCP_REORDER_MAX];
	uint32_t reorder_sequence[TCP_REORDER_MAX];
	uint32_t reorder_length[TCP_REORDER_MAX];
	unsigned reorder_count;
	/*
	 * With sack_on: the start of the segment last kept ahead of a gap,
	 * whose block an acknowledgement reports first (RFC 2018 section 4),
	 * while sack_recent_set; and a duplicate segment's range that the next
	 * acknowledgement reports once, in its first block (D-SACK, RFC 2883),
	 * while dsack_pending.  Guarded by the socket lock.
	 */
	uint32_t sack_recent;
	unsigned sack_recent_set;
	uint32_t dsack_start;
	uint32_t dsack_end;
	unsigned dsack_pending;
	/*
	 * ECN (RFC 3168) and Accurate ECN (RFC 9768).  ecn_mode is what this
	 * end's SYN asks for, net.tcp.ecn when the connection opened
	 * (TCP_ECN_ON or TCP_ECN_ACCURATE; else nothing), ecn_on what the
	 * handshake agreed (TCP_ECN_STATE_*).  ecn_ect says this end's new
	 * data goes ECT(0): not after a handshake segment went or came without
	 * ECN (a resent SYN-ACK), nor after the handshake showed the ECN
	 * field mangled on the path.  ecn_respond says the reports of marks
	 * are acted on (an Accurate ECN server that met a zeroed counter on
	 * the handshake's ACK does not).  The SYN-ACK echoes ecn_syn_field,
	 * the ECN field of the SYN (Accurate ECN).
	 *
	 * Under RFC 3168, ecn_ece says this end's segments carry ECE: from a
	 * packet marked CE until one with CWR comes (read without the socket
	 * lock by the output, which carries it); ecn_cwr says the next new
	 * data segment carries CWR, after a reaction.  ecn_recover is the
	 * end of what was sent at the last window cut, before which marks
	 * bring no other (one a round trip), while ecn_recover_set.
	 * ecn_no_undo says the cut of the recovery under way answered a
	 * mark, and no undo restores it.
	 *
	 * Under Accurate ECN: ecn_r_cep, ecn_r_e0b, ecn_r_e1b and ecn_r_ceb
	 * are the receiver's counters (r.cep, r.e0b, r.e1b, r.ceb: CE
	 * packets, and payload bytes received ECT(0), ECT(1) and CE), which
	 * every segment but a SYN reports, the low 3 bits of r.cep in ACE
	 * and the low 24 bits of the others in the option; the output reads
	 * them without the socket lock.  ecn_option_sent_e0b and the two
	 * after it are what the last option sent said, so that one goes when
	 * they move.  ecn_handshake_ace is ACE's encoding of the SYN-ACK's
	 * ECN field (RFC 9768 table 3), which the client's pure
	 * acknowledgements carry until data comes (0: none).  ecn_last_ce
	 * says the last packet received was marked CE, and ecn_ce_unacked
	 * counts the marks since this end last acknowledged, which bring an
	 * acknowledgement at once (RFC 9768 section 3.2.2.5.1).  ecn_s_cep,
	 * ecn_s_e0b, ecn_s_e1b and ecn_s_ceb are the sender's (s.cep, s.e0b,
	 * s.e1b, s.ceb), from the peer's reports; ecn_option_seen says an
	 * option came, without which ACE is read the cautious way (RFC 9768
	 * section 3.2.2.5.2).  ecn_bytes_e0 and the two after it are the
	 * payload bytes this end received with each codepoint, for TCP_INFO.
	 * All moved under the socket lock but where said.
	 */
	uint8_t ecn_mode;
	uint8_t ecn_on;
	uint8_t ecn_ect;
	uint8_t ecn_respond;
	uint8_t ecn_syn_field;
	uint8_t ecn_cwr;
	uint8_t ecn_recover_set;
	uint8_t ecn_no_undo;
	uint8_t ecn_handshake_ace;
	uint8_t ecn_last_ce;
	uint8_t ecn_option_seen;
	atomic_uint_t ecn_ece;
	uint32_t ecn_recover;
	unsigned ecn_ce_unacked;
	atomic_uint_t ecn_r_cep;
	atomic_uint_t ecn_r_e0b;
	atomic_uint_t ecn_r_e1b;
	atomic_uint_t ecn_r_ceb;
	atomic_uint_t ecn_option_sent_e0b;
	atomic_uint_t ecn_option_sent_e1b;
	atomic_uint_t ecn_option_sent_ceb;
	uint32_t ecn_s_cep;
	uint32_t ecn_s_e0b;
	uint32_t ecn_s_e1b;
	uint32_t ecn_s_ceb;
	uint32_t ecn_bytes_e0;
	uint32_t ecn_bytes_e1;
	uint32_t ecn_bytes_ce;
	/*
	 * The delivery rate estimation (draft-ietf-ccwg-bbr section 4.1.2),
	 * for every connection whatever its congestion control: the data
	 * delivered so far (rs_delivered, C.delivered) and when the last of it
	 * was (rs_delivered_us); when the first segment of the current flight
	 * went (rs_first_sent_us); the data marked lost so far, modulo 2^32
	 * (rs_lost, C.lost); and the delivered count past which the sending
	 * stops being application-limited (rs_app_limited, C.app_limited; 0:
	 * it is not).  An acknowledgement builds its sample from the newest
	 * segment it delivered (rs_have_sample): the delivered count and
	 * time when that segment went (rs_prior_delivered, rs_prior_us), the
	 * sending and acknowledging intervals (rs_send_elapsed_us,
	 * rs_ack_elapsed_us), what was in flight and lost then
	 * (rs_tx_in_flight, rs_lost_at_send), whether it was
	 * application-limited (rs_sample_app_limited), and when it went
	 * (rs_newest_sent_us).  ack_rtt_us is the acknowledgement's round
	 * trip (0: none), ack_newly_lost what it marked lost.  On the TCP
	 * clock in microseconds; under the socket lock.
	 */
	uint64_t rs_delivered;
	uint32_t rs_delivered_us;
	uint32_t rs_first_sent_us;
	uint32_t rs_lost;
	uint64_t rs_app_limited;
	uint64_t rs_prior_delivered;
	uint32_t rs_prior_us;
	uint32_t rs_send_elapsed_us;
	uint32_t rs_ack_elapsed_us;
	uint32_t rs_tx_in_flight;
	uint32_t rs_lost_at_send;
	uint32_t rs_newest_sent_us;
	uint8_t rs_have_sample;
	uint8_t rs_sample_app_limited;
	uint32_t ack_rtt_us;
	uint32_t ack_newly_lost;
	/* BBR's model and state while cc is TCP_CC_BBR (tcp-bbr.c); under the socket lock. */
	struct tcp_bbr bbr;
	struct tcp_counters counters;
};

int
tcp_init(void);
int
tcp_socket_create(
	int protocol,
	struct socket **result);
int
tcp_stats_copy(
	void *output,
	size_t capacity,
	size_t *needed,
	int superuser);
int
tcp_switch_get(
	unsigned name,
	unsigned *value);
int
tcp_switch_set(
	unsigned name,
	unsigned value);
#if CONFIG_TCP_TEST_LOSS
struct tcp_test_loss;

void
tcp_test_loss_get(
	struct tcp_test_loss *rule);
int
tcp_test_loss_set(
	const struct tcp_test_loss *rule);
#endif
const char *
tcp_cc_name(
	unsigned cc);
int
tcp_cc_lookup(
	const char *name,
	size_t length,
	unsigned *cc);
unsigned
tcp_cc_default(void);
void
tcp_cc_set_default(
	unsigned cc);

#endif
