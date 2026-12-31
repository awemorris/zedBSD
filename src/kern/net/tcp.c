/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The TCP socket implementation.
 *
 * A socket may have several segments outstanding at once, held oldest first
 * in a ring.  How many is bounded by that ring, the send buffer and the
 * windows, so a sender does not have to wait a round trip for each segment;
 * the send buffer grows with the congestion window, and a full ring with
 * the buffer, as far as the packet pool has room for the copies.  An
 * acknowledgement retires every segment it covers.  The network
 * worker's timer resends the oldest outstanding segment with exponential
 * backoff until it is acknowledged or the attempt is abandoned; the ones
 * behind it follow once it is taken.  Before that timeout, a flight whose
 * last segments may be lost is probed (RFC 8985's tail loss probe): two
 * round trips after the last send, the last segment goes again, so that
 * its acknowledgement shows a lost tail without waiting for the timeout;
 * a probe the device or the pool refuses is tried again soon, as a refused
 * resend of the timeout is, so that the tail does not wait for the timeout
 * either.
 *
 * A segment the device or the packet pool refuses stays in the ring unsent,
 * with every segment queued after it, and the writer goes on: the network
 * worker sends them in order on its next pass after the device has room (its
 * transmit completion runs one) or when the pool may have packets again.  A
 * pure acknowledgement refused the same way is counted and sent again with
 * them.
 *
 * One rule covers every send that is not the output retry's own: a send the
 * device or the pool refuses (a full queue, an empty pool) is never dropped
 * silently, and is not left to the retransmission timeout either.  Either
 * the output retry sends it again, or a timer set for it shortly does:
 *
 *   an entry's first sending      the entry stays unsent, with those behind it
 *   the timeout's resend          sent again after a short delay, the backoff
 *                                 taken back
 *   a recovery's resend           marked for another try
 *   a tail loss probe             a short timer sends the probe again
 *   the rest of an entry cut      the entry owes its tail (owed_offset), which
 *   into pieces by a smaller      the output retry sends before the unsent
 *   segment size                  entries
 *
 * A segment refused because its neighbour is still being resolved, or for a
 * lasting error, is lost as on the wire, and the timer deals with it.
 *
 * Whichever thread builds a segment of a connection (the writer, the
 * reader's window update, the network worker's acknowledgements, resends
 * and output retry), it builds it and hands it to the device under the
 * connection's output lock, so the device takes the connection's segments
 * in the order their headers were written.
 *
 * When the device of a connection's IPv4 way cuts TSO packets, the network
 * worker sends full new segments queued in a row as one: a packet of the
 * headers that lends the ring copies' payloads (a reference on each, the
 * copies never written), within the device's limits, the windows and a
 * millisecond of pacing (an eighth of the window without it).  A way that
 * cannot take it has the segments unsent again and sent one by one.
 *
 * TCP Small Queues, on by default and off with the boot token tcp.tsq=off:
 * through a
 * device that gives back each packet it sent
 * (NET_DEVICE_CAP_TX_DONE), a connection counts the bytes of its data
 * segments the device holds, and new data waits once they pass about a
 * millisecond at its pacing rate (resends of entries made unsent again at
 * twice that); the completion gives them back and wakes the network
 * worker.  With no queue in front of the device, a full-queue refusal also
 * bounds the connection to half of what the device held of it then,
 * growing by a segment a round trip, so that the device's refusal is not
 * what holds a fast sender back.  A closed connection is freed only when
 * no device holds a byte of it.
 *
 * A packet GRO merged from segments that followed one another in the input
 * queue (ipv4.c) is taken whole by an established connection when it
 * starts at receive_next: one lookup, one pass over its acknowledgement,
 * timestamps and window, its payloads queued in order one packet each,
 * and the counters, Accurate ECN's packet count and the delayed
 * acknowledgement moved by its segment count.  Any other is taken apart
 * and goes segment by segment, as they came.
 *
 * Listeners hold half-open children until their handshake completes and then
 * queue them for accept.  Payload is delivered in order only; anything else
 * is dropped and re-acknowledged.
 *
 * An AF_INET6 socket speaks IPv6 to an IPv6 peer, and IPv4 to
 * an IPv4-mapped one; a listener on [::] that is not IPV6_V6ONLY takes the
 * IPv4 connections for its port too, whose children are IPv4-mapped.
 */

#include "kern/net/tcp-socket.h"
#include "kern/net/byteorder.h"
#include "kern/net/net-device.h"
#include "kern/net/packet-buf.h"
#include "kern/net/route.h"
#include "kern/clock.h"
#include "kern/boot.h"
#include "kern/klog.h"
#include "kern/kmem.h"
#include "kern/platform.h"
#include "kern/poll.h"
#include "kern/sched.h"
#include "kern/signal.h"
#include "kern/process.h"
#include "kern/random.h"
#include "kern/random-crypto.h"
#include "kern/thread.h"
#include "kern/uaccess.h"
#include "internal.h"
#include "ipv6.h"
#include "tcp-cookie.h"
#include "tcp-cubic.h"
#include "wire.h"
#include <kern/kcrt.h>

#include <hal/hal.h>
#include <uapi/netinet.h>
#include <uapi/errno.h>
#include <uapi/sysctl.h>
#include <uapi/tcp-info.h>

#define TCP_FIN 0x01U
#define TCP_SYN 0x02U
#define TCP_RST 0x04U
#define TCP_PSH 0x08U
#define TCP_ACK 0x10U

/*
 * ECN's header bits: ECE and CWR in the flags byte, and AE, the low bit of
 * the data offset byte; once Accurate ECN is agreed the three make the ACE
 * counter (AE its high bit, ECE its low one) on every segment but a SYN.
 *
 * Values referenced: RFC 3168 section 6.1 (ECE, CWR); RFC 9768 sections
 * 3.1.1 and 3.2.2 (AE at bit offset 7, the ACE field).
 */
#define TCP_ECE 0x40U
#define TCP_CWR 0x80U
#define TCP_AE_BIT 0x01U
#define TCP_ACE_AE 0x4U
#define TCP_ACE_CWR 0x2U
#define TCP_ACE_ECE 0x1U
#define TCP_ACE_MASK 0x7U

/*
 * What a SYN asks of ECN, as tcp_passive_syn takes it: its AE, CWR and
 * ECE as ACE's bits, and the ECN field of its IP header above them.
 */
#define TCP_ECN_OFFER_FIELD_SHIFT 4U

/*
 * Accurate ECN's counters at the start (r.cep, r.e0b, r.e1b, r.ceb and the
 * sender's copies) and ACE's encoding of the IP ECN field of a SYN-ACK on
 * the acknowledgement of it (the same as the SYN-ACK's of a SYN's): Not-ECT,
 * ECT(1), ECT(0), CE.  An acknowledgement goes at once when this many CE
 * marks came since the last one, with data not yet acknowledged and
 * without (the Increment-Triggered ACKs).
 *
 * Values referenced: RFC 9768 section 3.2.1 (the initial values), tables 2
 * to 4 (the handshake encodings), section 3.2.2.5.1 (n = 2 and n = 3).
 */
#define TCP_ACCECN_CEP_START 5U
#define TCP_ACCECN_CEP_CE_SYN 6U
#define TCP_ACCECN_E0B_START 1U
#define TCP_ACCECN_E1B_START 1U
#define TCP_ACCECN_ACE_NOT_ECT 0x2U
#define TCP_ACCECN_ACE_ECT1 0x3U
#define TCP_ACCECN_ACE_ECT0 0x4U
#define TCP_ACCECN_ACE_CE 0x6U
#define TCP_ACCECN_ACK_MARKS_DATA 2U
#define TCP_ACCECN_ACK_MARKS 3U

/*
 * The Accurate ECN option: kind 172 (order 0: EE0B, ECEB, EE1B) or 174
 * (order 1: EE1B, ECEB, EE0B), each field the low 24 bits of a byte
 * counter; 11 bytes with the three.  This end sends order 0 whole, after a
 * NOP.
 *
 * Values referenced: RFC 9768 section 3.2.3 (figure 4 and table 5).
 */
#define TCP_OPTION_ACCECN0 172U
#define TCP_OPTION_ACCECN1 174U
#define TCP_ACCECN_OPTION_LENGTH 11U
#define TCP_ACCECN_OPTION_BYTES 12U
#define TCP_ACCECN_FIELD_MASK 0xffffffU

/* The fields of an Accurate ECN option, as tcp_accecn_option reports them. */
#define TCP_ACCECN_HAVE_E0B 0x1U
#define TCP_ACCECN_HAVE_CEB 0x2U
#define TCP_ACCECN_HAVE_E1B 0x4U

/*
 * What tcp_output_segment is asked (output): a pure acknowledgement that
 * would tell nothing new is not sent (NEWS_ONLY), the segment carries new
 * data, sent for the first time, which may go ECN-capable (NEW_DATA), and
 * a refusal by the device (TCP_REFUSAL_DEVICE) keeps the segment for the
 * output retry, so its packet is marked PACKET_BUF_TX_RETRIED (RETRIED).
 * A segment that nothing sends again after a refusal (a reset, a probe, a
 * SYN-ACK resent once) goes without RETRIED.
 */
#define TCP_OUTPUT_NEWS_ONLY 0x1U
#define TCP_OUTPUT_NEW_DATA 0x2U
#define TCP_OUTPUT_RETRIED 0x4U

/*
 * The largest payload a segment of this end carries: one standard packet
 * holds it after the default headroom (the link and IP headers) with a TCP
 * header of the longest options.  A connection's segments are its
 * send_mss: the smaller of the peer's offer and what the interface carries.
 */
#define TCP_SEGMENT_MAX (PACKET_BUF_STORAGE_SIZE - PACKET_BUF_DEFAULT_HEADROOM - 64U)

/*
 * The same in the largest frame, a jumbo one where the pool has them: the
 * segments of an interface whose frames are larger than a standard packet
 * holds.  A jumbo packet's storage is larger still, for datagrams.
 */
#define TCP_SEGMENT_MAX_JUMBO (PACKET_BUF_FRAME_STORAGE_SIZE - PACKET_BUF_DEFAULT_HEADROOM - 64U)

/*
 * The segment size towards an IPv4 peer behind a gateway: Ethernet's.  A
 * router between two jumbo networks may well carry only 1500-byte frames,
 * and one that sends no fragmentation needed (or a firewall that drops it)
 * would leave every larger segment lost unseen; the path MTU an ICMP
 * message reports (icmp_path_mtu) lowers the size from here.
 */
#define TCP_GATEWAY_MSS 1460U

/*
 * The segment size a connection falls to when its full-sized segments
 * time out twice in a row (net.tcp.pmtud_blackhole): a path that drops
 * larger packets with no ICMP message carries this much in all but the
 * most unusual tunnels.  Less the timestamps option when the connection
 * uses it, as the size a path MTU gives.
 *
 * Value referenced: Linux 6.12 net/ipv4/tcp_ipv4.c (the default of
 * net.ipv4.tcp_base_mss, which net.ipv4.tcp_mtu_probing = 1 falls back to).
 */
#define TCP_BLACKHOLE_MSS 1024U

/*
 * How many times the timer must have resent the oldest segment, with the
 * device taking the resend, before its next timeout falls back to
 * TCP_BLACKHOLE_MSS: the second timeout in a row of that segment is the
 * first that counts.  A resend the device or the pool refused, or one
 * lost for an unresolved neighbour, is not a segment that left the host
 * and went unanswered, and a timeout of another segment is another run.
 */
#define TCP_BLACKHOLE_RESENDS 1U

/*
 * The jumbo packets one connection holds at most: as copies in its send
 * ring, and promised by its receive window.  The pool has few of them
 * (PACKET_BUF_JUMBO_COUNT, some kept for the drivers' receive), so that one
 * connection leaves room for others; eight segments of a 9000-byte MTU
 * still keep a gigabit link busy over a LAN's round trip.
 */
#define TCP_SEND_JUMBO_MAX 8U
#define TCP_RECEIVE_JUMBO_MAX 8U

/*
 * The segment size a peer whose SYN offered none takes (RFC 9293 section
 * 3.7.1: 536 over IPv4; RFC 8200 section 8.3: 1220 over IPv6).
 */
#define TCP_DEFAULT_MSS 536U
#define TCP_DEFAULT_MSS6 1220U

/*
 * The least segment size a connection sends with, however small the MSS
 * the peer's SYN offered: an offer of a few bytes would have each write
 * cut into as many packets, which take the shared packet pool and the
 * CPU, and multiply the SACK work a peer can ask for (Linux added the
 * same floor for CVE-2019-11479).  Less the timestamps option when the
 * connection uses it, as any other size.
 *
 * Value referenced: Linux 6.12 include/net/tcp.h (TCP_MIN_SND_MSS, the
 * default of net.ipv4.tcp_min_snd_mss).
 */
#define TCP_SEND_MSS_MIN 48U

/*
 * The headroom of a segment's copy in the send ring: the default headroom
 * for the link and IP headers and a TCP header with the longest options,
 * which its first transmission pushes in front of the payload.  Two bytes
 * more than that put the frame of an IPv4 segment without options (54
 * bytes of headers) on a word, which is where the device's copy of it is
 * fastest.
 */
#define TCP_COPY_HEADROOM (PACKET_BUF_DEFAULT_HEADROOM + 62U)

/*
 * The most bytes of headers in front of a TSO packet's payload, which its
 * size limits count: the Ethernet header, an IPv4 header without options
 * and a TCP header with the longest options.
 */
#define TCP_TSO_HEADER_BOUND (14U + 20U + 20U + TCP_OPTIONS_MAX)

/* The most bytes an IPv4 datagram's total length counts. */
#define TCP_TSO_IPV4_TOTAL_MAX 65535U

/*
 * Without pacing, a TSO packet holds no more than this fraction of the
 * congestion window, and never fewer than TCP_TSO_SEGMENTS_MIN segments.
 *
 * Value referenced: Linux 7.2 net/ipv4/tcp_ipv4.c (the default of
 * net.ipv4.tcp_min_tso_segs, 2).
 */
#define TCP_TSO_CWND_DIVISOR 8U
#define TCP_TSO_SEGMENTS_MIN 2U

/*
 * TCP Small Queues: the layout of tsq_state (tcp-socket.h), the bytes a
 * device holds in its low bits.
 */
#define TCP_TSQ_BYTES 0x3fffffffU
#define TCP_TSQ_DEAD 0x40000000U
#define TCP_TSQ_THROTTLED 0x80000000U

/*
 * What a connection may keep queued in a device that reports its
 * completions: about a millisecond at its pacing rate (the rate shifted
 * right by TCP_TSQ_RATE_SHIFT), never under TCP_TSQ_SEGMENTS_MIN segments
 * nor over TCP_TSQ_LIMIT_MAX bytes, the cap until the first round-trip
 * sample gives a rate.  The rate is the window over the smoothed round
 * trip, times TCP_TSQ_RATIO_SLOW_START (in hundredths) while the window
 * is under half the slow start threshold and TCP_TSQ_RATIO_AVOIDANCE after
 * that, kept for every connection whatever net.tcp.pacing says; BBR uses
 * its own.  A resend of an entry made unsent again may keep twice the
 * limit (shifted left by TCP_TSQ_RESEND_SHIFT).
 *
 * Value referenced: Linux 7.2 net/ipv4/tcp_output.c
 * (tcp_small_queue_check: the pacing rate shifted by sk_pacing_shift,
 * at least twice the buffer's size, here two segments, and capped by
 * tcp_limit_output_bytes, then shifted left by its factor, which
 * tcp_xmit_retransmit_queue passes as 1; the check skipped while at most
 * one buffer is in flight, tcp_rtx_queue_empty_or_single_skb);
 * net/core/sock.c (sock_init_data_uid: sk_pacing_shift 10, sk_pacing_rate ~0
 * before a rate); net/ipv4/tcp_ipv4.c (tcp_sk_init:
 * net.ipv4.tcp_limit_output_bytes 4 << 20); net/ipv4/tcp_input.c
 * (tcp_update_pacing_rate: 200 % below half of ssthresh, 120 % after, of
 * the larger of the window and the packets out, over srtt);
 * net/ipv4/tcp_ipv4.c (net.ipv4.tcp_pacing_ss_ratio 200,
 * tcp_pacing_ca_ratio 120); net/mac80211/main.c (ieee80211_register_hw:
 * sk_pacing_shift 8 for a wireless device, a four times larger share).
 *
 * A connection through a wireless device (NET_DEVICE_CAP_WLAN) may keep
 * TCP_TSQ_RATE_SHIFT_WLAN's share instead (about four milliseconds), so
 * that the frames the device aggregates fill a burst.
 */
#define TCP_TSQ_RATE_SHIFT 10U
#define TCP_TSQ_RATE_SHIFT_WLAN 8U
#define TCP_TSQ_SEGMENTS_MIN 2U
#define TCP_TSQ_LIMIT_MAX (4U << 20)
#define TCP_TSQ_RATIO_SLOW_START 200U
#define TCP_TSQ_RATIO_AVOIDANCE 120U
#define TCP_TSQ_RESEND_SHIFT 1U

/*
 * The limit above leaves the excess to a queue in front of the device
 * (Linux's qdisc, under byte queue limits); here the device's own queue
 * is all there is, and a millisecond at a rate that counts the queue's
 * own delay in its round trip can be more than that queue holds.  So a
 * full-queue refusal of a counted segment bounds the connection by the
 * device as well: to what the devices held of it then, shifted right by
 * TCP_TSQ_CEILING_SHIFT, growing by one segment a smoothed round trip, as
 * a congestion window grows after it was halved, so that the bound finds
 * the room again that other connections gave back.  The bound applies to
 * resends as it is, not doubled.
 */
#define TCP_TSQ_CEILING_SHIFT 1U

/*
 * A device that aggregates frames (a wireless one) sends bursts that
 * fill by the queue's depth: halving the queue at a refusal thins them
 * and costs throughput.  The ring refuses a little before it is full, so
 * keeping seven eighths of what was held after a refusal still never
 * fills it.
 */
#define TCP_TSQ_CEILING_SHIFT_WLAN 3U

/*
 * The boot tokens of TCP Small Queues.  Without either, a segment is
 * counted through every device that gives its packets back;
 * TCP_TSQ_TOKEN says the same (it is accepted so that a command line that
 * has it keeps working), and TCP_TSQ_OFF_TOKEN, which wins over it,
 * counts none, so that a segment is handed to a device uncounted, as
 * through a device without completions.
 */
#define TCP_TSQ_TOKEN "tcp.tsq=on"
#define TCP_TSQ_OFF_TOKEN "tcp.tsq=off"

/* The modes the tokens choose. */
#define TCP_TSQ_MODE_OFF 0
#define TCP_TSQ_MODE_ON 1

/* The IPv4 and TCP headers without options, and the IPv6 and TCP headers. */
#define TCP_HEADERS 40U
#define TCP_HEADERS6 60U

/*
 * The congestion window a connection starts with (RFC 6928): ten segments,
 * but no more than 14600 bytes unless two segments are larger.
 */
#define TCP_INITIAL_WINDOW_SEGMENTS 10U
#define TCP_INITIAL_WINDOW_BYTES 14600U

/* The largest congestion window, well within 32 bits. */
#define TCP_CWND_MAX 0x40000000U

/*
 * Value referenced:
 * RFC 9406 section 4.2: HyStart++'s constants.  A round's least round
 * trip is taken from its first N_RTT_SAMPLE samples; RttThresh is the last
 * round's least over MIN_RTT_DIVISOR, within MIN_RTT_THRESH and
 * MAX_RTT_THRESH; Conservative Slow Start grows by a CSS_GROWTH_DIVISOR-th
 * of slow start's and lasts CSS_ROUNDS rounds.
 */
#define TCP_HYSTART_N_RTT_SAMPLE 8U
#define TCP_HYSTART_MIN_RTT_DIVISOR 8U
#define TCP_HYSTART_MIN_RTT_THRESH_US 4000U
#define TCP_HYSTART_MAX_RTT_THRESH_US 16000U
#define TCP_HYSTART_CSS_GROWTH_DIVISOR 4U
#define TCP_HYSTART_CSS_ROUNDS 5U

/*
 * How far ahead of now pacing lets the sending run, in microseconds: the
 * network worker wakes on a millisecond tick, so a pass sends up to a
 * millisecond's worth (at least two segments, tcp_pace_wait_us_locked).
 */
#define TCP_PACE_QUANTUM_US 1000U

/*
 * Value referenced:
 * Linux 6.12 net/ipv4/tcp_output.c (tcp_update_pacing_rate, the defaults
 * of net.ipv4.tcp_pacing_ss_ratio and tcp_pacing_ca_ratio): the pacing
 * rate is the window over the smoothed round trip times 2 in slow start
 * and 1.2 after it, here in tenths.
 */
#define TCP_PACE_RATIO_SLOW_START 20U
#define TCP_PACE_RATIO_AVOIDANCE 12U

/* The TCP option kinds this end reads in a SYN (RFC 9293 section 3.2). */
#define TCP_OPTION_END 0U
#define TCP_OPTION_NOP 1U
#define TCP_OPTION_MSS 2U
#define TCP_OPTION_WSCALE 3U
#define TCP_OPTION_SACK_PERMITTED 4U
#define TCP_OPTION_SACK 5U
#define TCP_OPTION_TIMESTAMP 8U

/* The most bytes of options a header holds (its data offset of 15 words less the fixed 5; RFC 9293 section 3.1). */
#define TCP_OPTIONS_MAX 40U

/*
 * The timestamps option (RFC 7323 section 3): kind 8 with a length of 10,
 * TSval and TSecr.  This end sends it after two NOPs (the section's
 * appendix A layout), twelve bytes that keep the options in words.
 */
#define TCP_TIMESTAMP_LENGTH 10U
#define TCP_TIMESTAMP_BYTES 12U

/*
 * Value referenced:
 * RFC 7323 section 5.5: a TS.Recent not renewed for 24 days is no longer
 * compared against by PAWS: a peer's millisecond clock may have moved more
 * than half its range since, past what the comparison modulo 2^32 tells.
 */
#define TCP_PAWS_IDLE kern_ms_to_ticks(24ULL * 24U * 60U * 60U * 1000U)

/*
 * Value referenced:
 * Linux 6.12 include/net/tcp.h (TCP_PAWS_WINDOW): PAWS rejects a TSval
 * only when it is more than one tick of the peer's clock older than
 * TS.Recent.  A peer whose segments are made on several processors may
 * send one stamped just before the millisecond after one stamped just
 * after it.
 */
#define TCP_PAWS_WINDOW 1U

/*
 * The longest round trip the echo of a timestamp gives a sample of, in
 * milliseconds: a minute, the longest timeout, so an echo of a sending
 * long ago (an idle connection's old TS.Recent at the peer) gives none,
 * and the microseconds stay within 32 bits.
 */
#define TCP_ECHO_SAMPLE_MAX_MS 60000U

/*
 * The most SACK blocks an acknowledgement carries: four fill the forty
 * bytes of options with the two NOPs in front (RFC 2018 section 3), three
 * beside the twelve bytes of the timestamps option.
 */
#define TCP_SACK_BLOCKS_MAX 4U
#define TCP_SACK_BLOCKS_MAX_TIMESTAMPS 3U

/* What the holes of a recovery that wait for their resend wait for (tcp_socket's resend_waits). */
#define TCP_RESEND_WAITS_WINDOW 1U
#define TCP_RESEND_WAITS_DEVICE 2U

/* The largest window scale shift (RFC 7323 section 2.3). */
#define TCP_WSCALE_MAX 14U

/*
 * The largest SO_SNDBUF or SO_RCVBUF a TCP socket takes, and the largest
 * receive buffer it grows to by itself (TCP_RECEIVE_AUTO_MAX): 4 MB where
 * the pool is large (the 64-bit machines), so that a window covers a fast
 * link over a longer round trip (2.5 Gbit/s over 10 ms takes 3 MB), as
 * Linux's tcp_rmem and FreeBSD's net.inet.tcp.recvbuf_max let it grow to a
 * few MB.  Elsewhere the common limit (SOCKET_BUFFER_MAX).  A buffer this
 * large takes 4096 packets of the receive queues' shared budget (a quarter
 * of the pool), so one connection at a time grows to it in full.
 */
#if PACKET_BUF_POOL_COUNT >= 1024U
#define TCP_BUFFER_MAX (4096U * 1024U)
#else
#define TCP_BUFFER_MAX SOCKET_BUFFER_MAX
#endif

/*
 * This end's window scale shift: the smallest that lets the window cover
 * the largest receive buffer a socket may ask for (TCP_BUFFER_MAX: for 4 MB,
 * 65535 << 7 is just under 8 MB and << 6 just under 4 MB; for 1 MB, << 5 is
 * just over 2 MB and << 4 just under 1 MB).  The windows it advertises then
 * go in steps of 128 (or 32) bytes, always rounded down.
 */
#if PACKET_BUF_POOL_COUNT >= 1024U
#define TCP_RECEIVE_WSCALE 7U
#else
#define TCP_RECEIVE_WSCALE 5U
#endif

/*
 * The receive buffer a connection starts with: twice the common default
 * where the pool is large (the 64-bit machines), so that a window of 128
 * KB, which the scale lets the peer see, keeps a fast link busy over a
 * longer round trip.  Its queue's packet limit takes that many bytes
 * however the segments are cut (TCP_RECEIVE_PACKETS of
 * SOCKET_STREAM_PACKET_BYTES).  SO_RCVBUF sets another, and on the 64-bit
 * machines the buffer grows by itself (TCP_RECEIVE_AUTO).
 */
#if PACKET_BUF_POOL_COUNT >= 1024U
#define TCP_RECEIVE_BUFFER (128U * 1024U)
#else
#define TCP_RECEIVE_BUFFER SOCKET_BUFFER_DEFAULT
#endif

/*
 * Whether a connection's receive buffer grows by itself, as the transfer
 * asks, from TCP_RECEIVE_BUFFER up to TCP_RECEIVE_AUTO_MAX: on the machines
 * whose pool has room for it (the 64-bit ones; the small pool of the
 * 32-bit boards keeps its fixed queue).  A connection whose window is what
 * holds the transfer back (a fast link with a round trip longer than 128
 * KB lasts: 2.5 Gbit/s over 1 ms takes 300 KB) would otherwise run at the
 * window over the round trip.  SO_RCVBUF turns it off for its socket.
 *
 * Procedure referenced: M. Fisk and W. Feng, "Dynamic Right-Sizing in
 * TCP", Los Alamos Computer Science Institute Symposium, 2001 (the
 * receiver takes the time one window's worth of data takes to arrive as
 * the round trip, and keeps its buffer at twice what one round trip
 * brings).
 */
#if PACKET_BUF_POOL_COUNT >= 1024U
#define TCP_RECEIVE_AUTO 1U
#else
#define TCP_RECEIVE_AUTO 0U
#endif

/*
 * The largest buffer a connection grows to by itself: the largest
 * SO_RCVBUF takes, which this end's window scale (TCP_RECEIVE_WSCALE)
 * still covers.
 */
#define TCP_RECEIVE_AUTO_MAX TCP_BUFFER_MAX

/*
 * The share of the packet pool the receive queues may take together
 * beyond each one's TCP_RECEIVE_PACKETS, grown by themselves or by
 * SO_RCVBUF: a quarter, so that a connection with the largest buffer
 * leaves the pool to the copies the senders keep and to the frames the
 * devices receive.
 */
#define TCP_RECEIVE_EXTRA_SHARE 4U

/*
 * What the buffer grows to, in eighths of what one round trip brings: a
 * quarter more than it.  Twice it (the measure the procedure above takes)
 * lets the peer queue a round trip's worth more in front of the link (the
 * window settles where the round trip has doubled), and the
 * acknowledgements of what this end sends the peer at the same time wait
 * behind that queue too: its round trip grows with it, and its sending
 * slows.  A quarter more still keeps the link busy while the queue the
 * window leaves stays short.
 */
#define TCP_RECEIVE_AUTO_GROWTH_EIGHTHS 10U

/*
 * The send buffer a connection starts with: on the 64-bit machines more
 * than their starting ring holds in segments of an Ethernet MTU (768 of
 * 1460 bytes), so a full ring grows (TCP_SEND_AUTO) unless SO_SNDBUF sets
 * a smaller buffer; elsewhere the common default, which is more than their
 * ring of 8 holds.
 */
#if PACKET_BUF_POOL_COUNT >= 1024U
#define TCP_SEND_BUFFER (1152U * 1024U)
#else
#define TCP_SEND_BUFFER SOCKET_BUFFER_DEFAULT
#endif

/*
 * Whether a connection's send buffer grows by itself with its congestion
 * window (tcp_send_auto_locked), and its ring with the buffer
 * (tcp_send_ring_grow): on the machines whose pool has room for it (the
 * 64-bit ones, whose ring may grow to TCP_SEND_QUEUE_MAX).  SO_SNDBUF turns
 * it off for its socket.  A path whose bandwidth-delay product is more than
 * the starting buffer (1 MB lasts 0.8 ms at 10 Gbit/s) would otherwise send
 * a buffer a round trip.
 */
#if PACKET_BUF_POOL_COUNT >= 1024U
#define TCP_SEND_AUTO 1U
#else
#define TCP_SEND_AUTO 0U
#endif

/*
 * The share of the pool's free packets one growth of a ring may promise to
 * its copies: half, so that a second large sender finds as much, and the
 * receive queues and the frames that only pass through the rest.
 */
#define TCP_SEND_RING_POOL_SHARE 2U

/*
 * The largest segment this end takes, which the SYN offers: an
 * Ethernet frame's 1500 bytes less the IP and TCP headers.  It fits one
 * packet's storage with its headers.
 */
#define TCP_RECEIVE_MSS 1460U

/* The same over IPv6, whose header is 20 bytes larger. */
#define TCP_RECEIVE_MSS6 1440U

/* How a listener matches a segment: not, on the wildcard address, or on the exact one. */
#define TCP_MATCH_NONE		0
#define TCP_MATCH_WILDCARD	1
#define TCP_MATCH_EXACT		2

/*
 * The addresses of a segment that came in: IPv4 ones (family AF_INET), or
 * IPv6 ones with the interface it came in on.
 */
struct tcp_segment_addresses {
	int family;
	uint32_t source;
	uint32_t destination;
	struct in6_addr source6;
	struct in6_addr destination6;
	unsigned ifindex;
};

/*
 * What a SYN that came to a listener offers, as tcp_segment_input reads
 * it for tcp_passive_syn: the peer's initial sequence number, its maximum
 * segment size (0: none offered), its window scale (-1: none), whether it
 * offers SACK and timestamps (and its TSval), what it asks of ECN
 * (TCP_ECN_OFFER_FIELD_SHIFT), whether it carries the Fast Open option
 * (fastopen) with a cookie of cookie_length bytes (0: a request for one),
 * and the bytes of data after its header_length bytes of header.
 */
struct tcp_syn_offer {
	uint32_t sequence;
	uint32_t mss;
	int wscale;
	int sack;
	int timestamps;
	uint32_t timestamp;
	unsigned ecn;
	int fastopen;
	uint8_t cookie_length;
	uint8_t cookie[TCP_FASTOPEN_MAX_COOKIE_LEN];
	size_t header_length;
	size_t data_length;
};

/*
 * What tcp_segment_input has read of a segment on an established
 * connection, for the receive fast path (tcp_input_fast): its sequence and
 * acknowledgement numbers, flags, header length, payload bytes, segments,
 * whether it carries timestamps with its TSval, and the tick clock read
 * once for the segment.  A packet GRO merged comes with its segments'
 * count and all their payload (the head's own in head_payload), and
 * window_sequence is its last segment's sequence number, which the window
 * came with (the sequence, for one segment).
 */
struct tcp_input_facts {
	uint32_t sequence;
	uint32_t acknowledgement;
	uint32_t window_sequence;
	uint8_t flags;
	size_t header_length;
	size_t payload_length;
	size_t head_payload;
	unsigned segments;
	int timestamped;
	uint32_t timestamp;
	uint64_t now;
};

/*
 * How many packets a socket's receive queue may hold.  The window is
 * SOCKET_STREAM_PACKET_BYTES for each one still free (the queue fills a
 * packet to at least that before it takes another), so this is what bounds
 * a transfer over a link with any delay (the common limit of 8 was
 * an 8 KB window, about 1 MB/s on a LAN).  The large pool of the 64-bit
 * machines gives a connection 128, the 128 KB of its buffer
 * (TCP_RECEIVE_BUFFER) however the peer cuts its segments: the window
 * promised is then always taken.  The small pool of the 32-bit boards keeps
 * the common limit.  CONFIG_TCP_RECEIVE_PACKETS sets another (a build that
 * measures longer round trips).
 */
#if defined(CONFIG_TCP_RECEIVE_PACKETS)
#define TCP_RECEIVE_PACKETS ((unsigned)CONFIG_TCP_RECEIVE_PACKETS)
#elif PACKET_BUF_POOL_COUNT >= 1024U
#define TCP_RECEIVE_PACKETS 128U
#elif PACKET_BUF_POOL_COUNT >= 256U
#define TCP_RECEIVE_PACKETS 44U
#else
#define TCP_RECEIVE_PACKETS SOCKET_RECEIVE_MESSAGES_MAX
#endif
/*
 * How many segments ahead of a gap a connection keeps: the
 * larger pool of the 64-bit machines has room for TCP_REORDER_MAX of them,
 * the small pool of the 32-bit boards for a few.
 */
#if PACKET_BUF_POOL_COUNT >= 256U
#define TCP_REORDER_LIMIT TCP_REORDER_MAX
#else
#define TCP_REORDER_LIMIT 4U
#endif
#define TCP_EPHEMERAL_FIRST 49152U
/* The initial retransmission timeout of RFC 6298, one second. */
#define TCP_INITIAL_RTO kern_ms_to_ticks(1000U)

/*
 * The least term the round-trip variation adds to the smoothed round-trip
 * time in the retransmission timeout: the timeout is
 * SRTT + max(G, 4 RTTVAR, 200 ms), always 200 ms beyond the round trip,
 * as Linux has it, so a peer that delays its acknowledgement up to 200 ms
 * does not look lost.  RFC 6298 section 2.4 asks for at least a second;
 * the user chose 200 ms (2026-10-13).
 */
#define TCP_RTO_MIN_TERM_US 200000U

/*
 * The timeout a connection starts its data with when its SYN had to be
 * resent and no round trip was measured (RFC 6298 section 5.7).
 */
#define TCP_SYN_RETRIED_RTO kern_ms_to_ticks(3000U)

/*
 * The persist timer (FreeBSD's): the probe interval is the RTO
 * doubled by the persist backoff and held between 5 and 60 seconds; the
 * backoff stops at its twelfth step; a peer silent through all of them is
 * given up after min(2 hours, RTO x the backoff's total, 2559); one this end
 * has closed to after 60 seconds of silence.
 */
#define TCP_PERSIST_MIN kern_ms_to_ticks(5000U)
#define TCP_PERSIST_MAX kern_ms_to_ticks(60000U)
#define TCP_PERSIST_SHIFT_MAX 12U
#define TCP_PERSIST_TOTAL_BACKOFF 2559U
#define TCP_PERSIST_IDLE_MAX kern_ms_to_ticks(7200000U)
#define TCP_PERSIST_CLOSED_IDLE kern_ms_to_ticks(60000U)

/*
 * The system's TCP_MAXUNACKTIME for a new socket, in milliseconds: 0 turns
 * the check off, as on FreeBSD (the user's decision, 2026-10-13).
 */
#ifndef CONFIG_TCP_MAXUNACKTIME_MS
#define CONFIG_TCP_MAXUNACKTIME_MS 0U
#endif

/*
 * The congestion control a new socket starts with until net.tcp.congestion
 * sets another (TCP_CC_RENO, TCP_CC_CUBIC or TCP_CC_BBR): CUBIC, as Linux,
 * Windows and FreeBSD have it, which keeps a long round trip's link busier
 * after a loss and is no slower on a LAN.  BBR is meant to take its place
 * once it has proved itself on real machines; this line is then the only
 * one that changes.
 */
#ifndef CONFIG_TCP_CC_DEFAULT
#define CONFIG_TCP_CC_DEFAULT TCP_CC_CUBIC
#endif

/* The congestion controls by number (TCP_CC_*), with the names TCP_CONGESTION and net.tcp.congestion give them. */
#define TCP_CC_COUNT 3U

/* The duplicate acknowledgements in a row that start a fast retransmit (RFC 5681 section 3.2). */
#define TCP_DUPLICATE_ACKS_FAST 3U

/*
 * The in-order segments one acknowledgement waits for at most; fewer are
 * acknowledged when the network worker has taken the segments that had
 * arrived (tcp_ack_flush), so a flight that pauses is acknowledged at
 * once.  RFC 5681 section 4.2 asks for every second full segment; the
 * 64-bit machines, whose receive window holds 128 segments, acknowledge
 * every eighth, as a receiver that merges segments (Linux's GRO) does
 * more sparsely still: at 10 Gbit/s an acknowledgement for every second
 * segment costs the sender more than the link (a peer handling 200,000
 * acknowledgements a second sent 3 Gbit/s, one handling a quarter of them
 * 5 Gbit/s).  The 32-bit boards, whose window is a few segments, keep two.
 */
#ifndef CONFIG_TCP_ACK_SEGMENTS
#if PACKET_BUF_POOL_COUNT >= 1024U
#define CONFIG_TCP_ACK_SEGMENTS 8
#else
#define CONFIG_TCP_ACK_SEGMENTS 2
#endif
#endif
#define TCP_ACK_SEGMENTS ((unsigned)CONFIG_TCP_ACK_SEGMENTS)

/*
 * What an immediate resend (retransmit_immediate) is for: a
 * loss (a fast retransmit or a partial acknowledgement's), whose resend
 * stops any timing, or a probe the reopened window now takes,
 * which stops only its own.
 */
#define TCP_IMMEDIATE_LOSS 1U
#define TCP_IMMEDIATE_PROBE 2U

/*
 * The tail loss probe's timeout (RFC 8985 section 7.2): twice the smoothed
 * round trip, plus the longest a peer may delay its acknowledgement when one
 * segment alone is in flight, else a floor of two milliseconds (Linux's
 * TCP_TIMEOUT_MIN), so that a round trip shorter than the clock's tick does
 * not make the probe chase every flight.
 */
#define TCP_TLP_DELAYED_ACK_US 200000U
#define TCP_TLP_FLOOR_US 2000U

/*
 * RACK (RFC 8985 section 6.2): the least round trip is the minimum of the
 * last five minutes (Linux's tcp_min_rtt_wlen), the reordering window grows
 * by D-SACKs to at most this many quarters of it, and keeps its growth for
 * this many recoveries.
 */
#define TCP_RACK_MIN_RTT_WINDOW_MS 300000U
#define TCP_RACK_REO_WND_MULT_MAX 16U
#define TCP_RACK_REO_WND_PERSIST 16U

/* The longest round-trip sample taken, so the sums in microseconds stay within 32 bits. */
#define TCP_RTT_SAMPLE_MAX_US 60000000U
/* How long closing a connection waits for room in its retransmission ring for the FIN. */
#define TCP_CLOSE_DRAIN_MS 10000U

/*
 * The maximum segment lifetime (RFC 9293 section 3.4.2), and TIME_WAIT,
 * which lasts twice that (section 3.6.1): a segment of the connection
 * still on its way has died out before the four-tuple is used again.
 * 30 seconds is Linux's and FreeBSD's MSL.
 */
#define TCP_MSL_MS 30000U
#define TCP_TIME_WAIT_MS (2U * TCP_MSL_MS)

/*
 * How long a connection whose file is closed waits in FIN_WAIT_2 for the
 * peer's FIN: no one can read the rest of the stream, and a peer that
 * never closes would hold it for ever (Linux's tcp_fin_timeout).
 */
#define TCP_FIN_WAIT_2_MS 60000U

/*
 * The most connections whose files are closed that wait out TIME_WAIT at
 * once; one more skips it and is freed at once (Linux's
 * tcp_max_tw_buckets), so a host that closes many connections first does
 * not run out of memory or of ports.
 */
#define TCP_TIME_WAIT_MAX 256U

/* What a closing connection waits for. */
enum tcp_drain {
	/* A free entry in the retransmission ring, for the FIN. */
	TCP_DRAIN_ROOM,
	/* Every byte of data acknowledged; a FIN may still be outstanding. */
	TCP_DRAIN_DATA,
};
/*
 * The pause before sending again when buffers are short: a connect whose
 * SYN found no packet for its copy; a writer whose copy found none; the
 * output retry of segments the packet pool refused, or a device that
 * refused again on a retry that sent nothing; and a timer's resend the
 * device refused again.
 */
#define TCP_SYN_RETRY_MS 250U
#define TCP_SEND_RETRY_MS 10U

/*
 * When the output retry runs at the latest after a full device refused a
 * segment.  The device's transmit completion runs the network
 * worker sooner; this is for a device that runs it for nothing.
 */
#define TCP_OUTPUT_RETRY_DEVICE_MS 1U

/*
 * The most pure acknowledgements of one receive_next kept to be sent again:
 * three duplicates are what a peer's fast retransmit waits for.
 */
#define TCP_ACK_PENDING_MAX 3U

/*
 * The longest the retransmission timeout grows to as it doubles for each
 * resend: RFC 6298 section 2.5 allows a maximum of at least 60 seconds.
 */
#define TCP_RETRANSMIT_TIMEOUT_MAX kern_ms_to_ticks(60000U)

/*
 * How long the timer goes on resending the oldest segment before the
 * attempt is given up (RFC 1122 section 4.2.3.5, R2), counted from the
 * first timeout after the peer last answered.  R2 is at least 100 seconds
 * for data and at least 3 minutes for a SYN; a time rather than a count of
 * resends, so it holds whatever the timeouts are.
 */
#define TCP_GIVE_UP_DATA_MS 100000U
#define TCP_GIVE_UP_SYN_MS 180000U

/*
 * A test build may start every connection's sequence numbers this many
 * bytes before they wrap, so that a transfer of a few times
 * that many bytes crosses the wrap every time instead of one time in
 * four for a gigabyte.  0, the default, chooses them as usual.
 */
#ifndef CONFIG_TCP_ISN_WRAP_BEFORE
#define CONFIG_TCP_ISN_WRAP_BEFORE 0U
#endif

/*
 * The initial sequence number is a clock plus a keyed hash of the
 * connection's four-tuple (RFC 6528 section 3): the clock moves on once
 * every TCP_ISN_CLOCK_US microseconds, so the numbers of successive
 * connections of one four-tuple go up, and the hash, which takes a key of
 * TCP_ISN_KEY_BYTES secret bytes, puts each four-tuple at a place in the
 * sequence space that a third party cannot work out.
 */
#define TCP_ISN_CLOCK_US 4U
#define TCP_ISN_KEY_BYTES 32U

/*
 * The uses of the four-tuple's keyed hash (tcp_tuple_hash): the initial
 * sequence number, the timestamps' offset, and a SYN cookie's hash
 * (tcp-cookie.c), which follows the same key and four-tuple.
 */
#define TCP_TUPLE_HASH_ISN 0U
#define TCP_TUPLE_HASH_TIMESTAMP 1U
#define TCP_TUPLE_HASH_COOKIE 2U

/* The most bytes of a four-tuple as tcp_tuple_layout lays it out: the family, two IPv6 addresses and two ports. */
#define TCP_TUPLE_BYTES (1U + 16U + 2U + 16U + 2U)

/*
 * The Fast Open option (RFC 7413 section 4.1.1): kind 34, its length 2 for
 * a request and 6 to 18 (even) with a cookie of 4 to 16 bytes.  This end's
 * cookies are 8 bytes, SipHash-2-4's output; the option goes after two
 * NOPs, 12 bytes with a cookie of 8 and 4 for a request.
 *
 * Values referenced: RFC 7413 section 4.1.1 (kind 34, the lengths);
 * FreeBSD 15.0-RELEASE sys/netinet/tcp_fastopen.h
 * (TCP_FASTOPEN_COOKIE_LEN 8).
 */
#define TCP_OPTION_FASTOPEN 34U
#define TCP_FASTOPEN_COOKIE_BYTES 8U

/*
 * Fast Open's keeping of keys and paths: a server's key is replaced every
 * TCP_FASTOPEN_KEY_PERIOD_MS, the one before still checking cookies for a
 * period; a client's cache holds TCP_FASTOPEN_CACHE_SIZE servers, and a
 * path whose Fast Open failed goes without it for
 * TCP_FASTOPEN_DISABLE_MS.  At most TCP_FASTOPEN_PENDING_MAX connections
 * opened with SYN data wait for their handshake at once (RFC 7413 section
 * 4.2's PendingFastOpenRequests, here for the whole system); more go as
 * plain handshakes.
 *
 * Values referenced: FreeBSD 15.0-RELEASE sys/netinet/tcp_fastopen.c
 * (net.inet.tcp.fastopen.autokey 120 seconds, TCP_FASTOPEN_MAX_KEYS 2,
 * TCP_FASTOPEN_PATH_DISABLE_TIME_DEFAULT 900 seconds, the pending limit of
 * half the listen queue).
 */
#define TCP_FASTOPEN_KEY_PERIOD_MS 120000U
#define TCP_FASTOPEN_CACHE_SIZE 16U
#define TCP_FASTOPEN_DISABLE_MS 900000U
#define TCP_FASTOPEN_PENDING_MAX (TCP_LISTEN_BACKLOG_MAX / 2U)

/* The data a client's SYN carries without a segment size from its cache (RFC 7413 section 4.1.3: IPv4's and IPv6's defaults). */
#define TCP_FASTOPEN_MSS_DEFAULT 536U
#define TCP_FASTOPEN_MSS_DEFAULT6 1220U

/* How a reset that came in is taken (RFC 5961 section 3.2). */
enum tcp_reset_check {
	/* Its sequence number is not within the window: it is ignored. */
	TCP_RESET_IGNORE,
	/* It is within the window but not the next expected: a challenge acknowledgement answers it. */
	TCP_RESET_CHALLENGE,
	/* It is exactly the next sequence number expected: the connection is reset. */
	TCP_RESET_ACCEPT,
};

/*
 * What became of a segment handed to the output, and how it is sent again.
 * Only DEVICE and WAIT keep a segment unsent for the output retry; LOST and
 * HARD leave it sent, to the retransmission timer.
 */
enum tcp_refusal {
	/* The device took it. */
	TCP_REFUSAL_NONE,
	/* A full device queue: on the network worker's next pass, which the device's transmit completion runs. */
	TCP_REFUSAL_DEVICE,
	/* An empty packet pool: after TCP_SEND_RETRY_MS. */
	TCP_REFUSAL_WAIT,
	/*
	 * A neighbour still being resolved (IPv4 asked ARP for it): lost as on
	 * the wire, so the timer's backoff and R2 bound how often ARP is asked
	 * again and when a peer that never answers is given up.
	 */
	TCP_REFUSAL_LOST,
	/* An error that will not pass (no route, a device gone, too large). */
	TCP_REFUSAL_HARD,
};

/*
 * The system's idle probing for SO_KEEPALIVE, which a new socket starts
 * from (TCP_KEEPIDLE, TCP_KEEPINTVL and TCP_KEEPCNT change a socket's).
 * The defaults are the traditional ones: probe after two hours of silence,
 * then every 75 seconds, and give up after nine unanswered probes.  A build
 * may shorten them so the behaviour can be observed in a test that does
 * not run for hours.
 */
#ifndef CONFIG_TCP_KEEPALIVE_IDLE_MS
#define CONFIG_TCP_KEEPALIVE_IDLE_MS 7200000U
#endif
#ifndef CONFIG_TCP_KEEPALIVE_INTERVAL_MS
#define CONFIG_TCP_KEEPALIVE_INTERVAL_MS 75000U
#endif
#ifndef CONFIG_TCP_KEEPALIVE_COUNT
#define CONFIG_TCP_KEEPALIVE_COUNT 9U
#endif

/*
 * The most connections a listener holds for accept(2), half-open and
 * established together (listen(2)'s backlog is cut to it).
 */
#define TCP_LISTEN_BACKLOG_MAX 128U

/*
 * The number of sockets the retransmission timer snapshots on its own
 * stack.  More registered sockets are snapshotted into an allocated array
 * sized to them, so the timer reaches every socket.
 */
#define TCP_TIMER_STACK_SNAPSHOT 32U

/*
 * One TCP socket, as the registry links it.
 *
 * Once its file is closed, a connection still closing keeps a socket
 * reference of its own (orphaned), so that its FIN and the data before it
 * are sent again until taken, and the peer's FIN is acknowledged, after
 * close() has returned (RFC 9293 section 3.6).  The reference is dropped
 * when the connection reaches CLOSED: TIME_WAIT over, the last ACK taken,
 * the attempt given up or a reset; the last reference frees the endpoint.
 * close_deadline is when TIME_WAIT ends, or when an orphaned connection
 * stops waiting in FIN_WAIT_2 for the peer's FIN (0: neither), and
 * time_wait_slot says the connection holds one of tcp_time_wait_count's.
 * All three are guarded by the socket lock.
 */
struct tcp_endpoint {
	struct tcp_socket tcp;
	struct tcp_endpoint *next;
	unsigned orphaned;
	uint64_t close_deadline;
	unsigned time_wait_slot;
};

/*
 * The persist backoff, FreeBSD's tcp_backoff: the multiple of the RTO at
 * each step of persist_shift.  Constant for the kernel's life.
 */
static const unsigned tcp_persist_backoff[TCP_PERSIST_SHIFT_MAX + 1U] = {
	1U, 2U, 4U, 8U, 16U, 32U, 64U, 128U, 256U, 512U, 512U, 512U, 512U
};

static struct tcp_endpoint *tcp_sockets;
/*
 * The last connection matched by tcp_lookup().
 *
 * Guarded by tcp_registry_lock: written only when a connection (never a
 * listener) is matched by the list walk, and cleared under the same lock
 * before an endpoint is unlinked from tcp_sockets and freed.
 */
static struct tcp_endpoint *tcp_lookup_last;
static uint16_t next_ephemeral;
static struct spinlock tcp_registry_lock;

/*
 * Closed connections whose segments a device still holds, linked through
 * next under tcp_registry_lock: the network worker frees each once its
 * devices gave every byte back (tcp_tsq_reap).
 */
static struct tcp_endpoint *tcp_tsq_dead;

/*
 * The mode of TCP Small Queues, one of TCP_TSQ_MODE_*: counted through
 * every device that gives its packets back (the default), or not at all,
 * where a segment is handed to a device uncounted.
 *
 * tcp_init writes it once, before the network worker thread exists, and
 * every later access only reads it, so it needs no lock.
 */
static int tcp_tsq_mode = TCP_TSQ_MODE_ON;

/*
 * The congestion control a new socket starts with (TCP_CC_*), which
 * net.tcp.congestion sets: one word, read and written atomically under no
 * lock (a socket made meanwhile takes the old one or the new).
 */
static unsigned tcp_cc_default_value = CONFIG_TCP_CC_DEFAULT;

/* The names of the congestion controls by number (TCP_CC_*), which TCP_CONGESTION and net.tcp.congestion use. */
static const char *const tcp_cc_names[TCP_CC_COUNT] = { "reno", "cubic", "bbr" };

/*
 * The connections owing a delayed acknowledgement, linked by ack_next,
 * each holding a socket reference the flush drops (tcp_ack_flush).  The
 * lock guards the head and the links.
 */
static struct tcp_socket *tcp_ack_head;
static struct spinlock tcp_ack_lock;

/*
 * Whether new segments are judged lost by RACK (RFC 8985) as well as by
 * the SACK scoreboard and duplicates (net.tcp.rack, 1 by default).  Read
 * without a lock: a socket sees the old or the new value.
 */
static unsigned tcp_rack_enabled = 1U;

/* Whether a timeout is checked by F-RTO (RFC 5682) for being spurious (net.tcp.frto, 1 by default); read as tcp_rack_enabled. */
static unsigned tcp_frto_enabled = 1U;

/* Whether a connection idle for longer than its timeout starts again from the initial window (net.tcp.slow_start_after_idle, 1 by default); read as tcp_rack_enabled. */
static unsigned tcp_idle_restart_enabled = 1U;

/* Whether connections pace their segments (net.tcp.pacing, 0 by default); read as tcp_rack_enabled. */
static unsigned tcp_pacing_enabled = 0U;

/* Whether the first slow start is watched by HyStart++ (net.tcp.hystart, 1 by default); read as tcp_rack_enabled. */
static unsigned tcp_hystart_enabled = 1U;

/* Whether new connections offer the timestamps option (net.tcp.timestamps, 1 by default); read as tcp_rack_enabled. */
static unsigned tcp_timestamps_enabled = 1U;

/* Whether IPv4's fragmentation needed lowers the segment size (net.tcp.pmtud, 1 by default); read as tcp_rack_enabled. */
static unsigned tcp_pmtud_enabled = 1U;

/* Whether two timeouts of a full-sized segment cut it to TCP_BLACKHOLE_MSS (net.tcp.pmtud_blackhole, 1 by default); read as tcp_rack_enabled. */
static unsigned tcp_pmtud_blackhole_enabled = 1U;

/*
 * What new connections do about ECN (net.tcp.ecn, TCP_ECN_*: by default
 * they agree when asked and do not ask); read as tcp_rack_enabled.
 *
 * Values referenced: FreeBSD 15.0-RELEASE sys/netinet/tcp_ecn.c
 * (V_tcp_do_ecn: the default 2).
 */
static unsigned tcp_ecn_mode = TCP_ECN_ACCEPT;

/*
 * When a listener answers a SYN with a SYN cookie (net.tcp.syncookies,
 * TCP_SYNCOOKIES_*: by default once its half-open connections fill its
 * backlog); read as tcp_rack_enabled.
 */
static unsigned tcp_syncookies_mode = TCP_SYNCOOKIES_ON;

/*
 * Which sides may use Fast Open (net.tcp.fastopen, TCP_FASTOPEN_CLIENT and
 * TCP_FASTOPEN_SERVER; neither by default); read as tcp_rack_enabled.
 */
static unsigned tcp_fastopen_mode = 0U;

/*
 * A server's Fast Open keys (RFC 7413 section 4.1.2): tcp_fastopen_keys[0]
 * makes the cookies given now, tcp_fastopen_keys[1], the one it replaced,
 * still checks them, tcp_fastopen_key_count says how many of the two are
 * made (0 until the first SYN that asks for Fast Open), and
 * tcp_fastopen_key_ticks is when the current one was made.  Under
 * tcp_fastopen_lock.
 */
static uint8_t tcp_fastopen_keys[2][TCP_SIPHASH_KEY_BYTES];
static unsigned tcp_fastopen_key_count;
static uint64_t tcp_fastopen_key_ticks;

/*
 * One server a client knows for Fast Open: its address and port (family 0:
 * the entry is free), the cookie it gave (cookie_length 0: none) and its
 * segment size, when the entry was last used, and until when Fast Open to
 * it is not tried (0: it is), after a SYN with data went unanswered or
 * unacknowledged (RFC 7413 section 4.1.3.1).
 */
struct tcp_fastopen_server {
	unsigned family;
	uint32_t address;
	struct in6_addr address6;
	uint16_t port;
	uint8_t cookie_length;
	uint8_t cookie[TCP_FASTOPEN_MAX_COOKIE_LEN];
	uint32_t mss;
	uint64_t used_ticks;
	uint64_t disabled_until;
};

/* The client's cache of servers, the least recently used replaced first; under tcp_fastopen_lock. */
static struct tcp_fastopen_server tcp_fastopen_cache[TCP_FASTOPEN_CACHE_SIZE];

/* The lock of Fast Open's keys and cache, a leaf lock never taken under a socket lock. */
static struct spinlock tcp_fastopen_lock;

/*
 * The connections opened with SYN data whose handshake is not complete
 * (each with tfo_pending set), within TCP_FASTOPEN_PENDING_MAX.  A child
 * takes a place by compare and exchange and gives it back when the
 * handshake ends or the socket is freed.  No lock guards it.
 */
static atomic_uint_t tcp_fastopen_pending;

#if CONFIG_TCP_TEST_LOSS
/*
 * The test kernel's loss rule (net.tcp.test_loss) with what it has counted
 * and dropped, and the last data segment it dropped as a flight's tail (a
 * resend of it goes); under tcp_test_loss_lock, a leaf lock.
 */
static struct tcp_test_loss tcp_test_loss_rule;
static uint32_t tcp_test_loss_tail_sequence;
static int tcp_test_loss_tail_set;
static struct spinlock tcp_test_loss_lock;
#endif

/*
 * The packets all receive queues together may take beyond their
 * TCP_RECEIVE_PACKETS (tcp_socket.receive_extra_packets, summed): it stays
 * within TCP_RECEIVE_EXTRA_SHARE of the pool, a socket adding to it only
 * by compare and exchange and taking its part back when it closes.  No
 * lock guards it.
 */
static atomic_uint_t tcp_receive_extra_packets;

/*
 * How many orphaned connections wait out TIME_WAIT now (each one with
 * time_wait_slot set), within TCP_TIME_WAIT_MAX.  A connection takes a
 * slot only by compare and exchange and gives it back when it is freed.
 * No lock guards it.
 */
static atomic_uint_t tcp_time_wait_count;

/*
 * Set when input made an immediate resend or output due and the network
 * worker should run another pass of tcp_timer_run() before it sleeps;
 * tcp_timer_run() clears it as a pass starts.  No lock guards it.
 */
static atomic_uint_t tcp_pass_wanted;

/*
 * The secret keys of the initial sequence numbers' hash: the first made
 * when TCP starts, from what the random number generator has by then, and
 * the second made once from a seeded generator when the first was made
 * before the generator was seeded.  A key is written once, before its
 * index is published in tcp_isn_key_index, and never changes after, so
 * the hash reads it without a lock.
 */
static uint8_t tcp_isn_keys[2][TCP_ISN_KEY_BYTES];

/*
 * Which of tcp_isn_keys the hash uses now: 0, then 1 once the second key
 * is written.  It is published with release ordering and read with
 * acquire ordering, so a reader that sees 1 sees the key written.
 */
static atomic_uint_t tcp_isn_key_index;

/*
 * Whether the second key is still to be made: 0 while the first key was
 * made before the generator was seeded and no one has started on the
 * second, 1 once a caller has claimed the making of it by compare and
 * exchange, or when the first key needs no successor.  It goes from 0 to
 * 1 once and never back.
 */
static atomic_uint_t tcp_isn_rekey_claimed;

static struct tcp_endpoint * tcp_endpoint(struct socket *socket);
static void tcp_forget_peer(struct tcp_endpoint *endpoint);
static void tcp_listener_remove(struct tcp_endpoint *child);
static void tcp_listener_established(struct tcp_endpoint *child);
static int tcp_port_in_use(const struct tcp_endpoint *candidate, int strict);
static int tcp_endpoint_is_connection(const struct tcp_endpoint *endpoint);
static int tcp_same_peer(const struct tcp_endpoint *left, const struct tcp_endpoint *right);
static int tcp_connection_duplicate_locked(const struct tcp_endpoint *candidate);
static int tcp_allocate_port_locked(struct tcp_endpoint *endpoint);
static int tcp_route(struct tcp_endpoint *endpoint, struct net_device **device, uint32_t *source);
static int tcp_route_cached(struct tcp_endpoint *endpoint, struct net_device **device, uint32_t *source, uint32_t *next_hop);
static void tcp_route_remember(struct tcp_endpoint *endpoint, struct net_device *device, uint32_t source, unsigned long generation);
static int tcp_send_segment_at(struct tcp_endpoint *endpoint, uint32_t sequence, uint8_t flags, const void *data, size_t length);
static int tcp_send_segment_news(struct tcp_endpoint *endpoint, uint32_t sequence, uint8_t flags, const void *data, size_t length, unsigned output);
static int tcp_send_segment_cut(struct tcp_endpoint *endpoint, uint32_t sequence, uint8_t flags, const void *data, size_t length, unsigned output, size_t *taken);
static void tcp_owe_tail_locked(struct tcp_endpoint *endpoint, uint32_t start, enum tcp_refusal refusal, uint64_t now);
static void tcp_blackhole_check_locked(struct tcp_endpoint *endpoint, size_t length);
static int tcp_path_mss_lower_locked(struct tcp_endpoint *endpoint, uint32_t mss);
static void tcp_info_fill_locked(struct tcp_endpoint *endpoint, uint64_t now, struct tcp_info *info);
static uint8_t tcp_info_state(enum tcp_state state);
static uint32_t tcp_info_sack_blocks_locked(const struct tcp_endpoint *endpoint);
static uint32_t tcp_info_us(uint64_t ticks);
static int tcp_output_segment(struct tcp_endpoint *endpoint, uint32_t sequence, uint8_t flags, const void *data, size_t length, struct packet_buf *carrier, unsigned output);
static int tcp_output_segment_owned(struct tcp_endpoint *endpoint, uint32_t sequence, uint8_t flags, const void *data, size_t length, struct packet_buf *carrier, unsigned output);
static int tcp_send_segment_carried(struct tcp_endpoint *endpoint, uint32_t sequence, uint8_t flags, struct packet_buf *carrier);
static void tcp_stats_fill_locked(const struct tcp_endpoint *endpoint, uint64_t now, int superuser, struct tcp_stats_entry *entry);
static int tcp_allocate_port(struct tcp_endpoint *endpoint);
static enum tcp_refusal tcp_refusal_of(int error);
static uint64_t tcp_refusal_delay(enum tcp_refusal refusal);
static int tcp_refusal_retries(enum tcp_refusal refusal);
static unsigned tcp_sent_count_locked(const struct tcp_endpoint *endpoint);
static void tcp_tsq_reap(void);
static int tcp_tsq_mode_of(const char *line);
static int tcp_tsq_counts(const struct net_device *device, size_t payload);
static unsigned tcp_tsq_rate_shift(const struct net_device *device);
static void tcp_tsq_done(void *owner, unsigned bytes);
static int tcp_tsq_charge(struct tcp_endpoint *endpoint, const struct net_device *device, struct packet_buf *packet, size_t payload);
static void tcp_tsq_device_full(struct tcp_endpoint *endpoint);
static void tcp_tsq_settle(struct tcp_endpoint *endpoint, struct packet_buf *packet, int error);
static uint32_t tcp_tsq_ceiling_locked(const struct tcp_endpoint *endpoint);
static uint32_t tcp_tsq_limit_locked(const struct tcp_endpoint *endpoint, int resend);
static int tcp_tsq_holds_locked(struct tcp_endpoint *endpoint, int resend);
static void tcp_tsq_hold_locked(struct tcp_endpoint *endpoint, uint64_t now);
static void tcp_tsq_free(struct tcp_endpoint *endpoint);
static uint32_t tcp_sent_end_locked(const struct tcp_endpoint *endpoint);
static void tcp_mark_sent_locked(struct tcp_endpoint *endpoint, uint64_t now);
static void tcp_unmark_sent_locked(struct tcp_endpoint *endpoint, const struct packet_buf *packet);
static void tcp_output_refused_locked(struct tcp_endpoint *endpoint, enum tcp_refusal refusal, int progressed, uint64_t now);
static void tcp_output_retry_settle_locked(struct tcp_endpoint *endpoint);
static int tcp_output_retry_due_locked(const struct tcp_endpoint *endpoint, uint64_t now);
static void tcp_output_retry(struct tcp_endpoint *endpoint, uint8_t *payload, uint64_t now);
static void tcp_send_unsent(struct tcp_endpoint *endpoint, uint8_t *payload);
static struct packet_buf *tcp_tso_take_locked(struct tcp_endpoint *endpoint, uint8_t flags, unsigned *count, uint8_t *tso_flags);
static int tcp_tso_entry_fits_locked(const struct tcp_endpoint *endpoint, const struct tcp_pending *entry, uint32_t mss, uint32_t bytes, uint32_t limit);
static void tcp_tso_unmark_locked(struct tcp_endpoint *endpoint, uint32_t sequence, unsigned count);
static void tcp_send_ack_pending(struct tcp_endpoint *endpoint);
static int tcp_send_ack(struct tcp_endpoint *endpoint, int duplicate);
static int tcp_send_ack_news(struct tcp_endpoint *endpoint, int duplicate, int news_only);
static int tcp_sequence_before(uint32_t left, uint32_t right);
static int tcp_sequence_at_or_before(uint32_t left, uint32_t right);
static uint32_t tcp_initial_sequence(const struct tcp_endpoint *endpoint);
static uint32_t tcp_tuple_hash(const struct tcp_endpoint *endpoint, uint8_t use);
static const uint8_t * tcp_isn_key(void);
static size_t tcp_tuple_layout(const struct tcp_endpoint *endpoint, uint8_t tuple[TCP_TUPLE_BYTES]);
static size_t tcp_segment_tuple(const struct tcp_segment_addresses *addresses, uint16_t local_port, uint16_t remote_port, uint8_t tuple[TCP_TUPLE_BYTES]);
static uint32_t tcp_tuple_bytes_hash(const uint8_t *tuple, size_t length, uint8_t use);
static void tcp_isn_key_init(void);
static void tcp_connect_source(struct tcp_endpoint *endpoint);
static int tcp_abort_resets(enum tcp_state state);
static void tcp_abort_connection(struct tcp_endpoint *endpoint);
static int tcp_syn_sent_acceptable_locked(const struct tcp_endpoint *endpoint, uint8_t flags, uint32_t acknowledgement);
static uint64_t tcp_backoff_timeout(uint64_t rto, unsigned count);
static uint64_t tcp_rto_locked(const struct tcp_endpoint *endpoint);
static void tcp_rtt_sample_us_locked(struct tcp_endpoint *endpoint, uint32_t sample_us);
static void tcp_rtt_forget_locked(struct tcp_endpoint *endpoint);
static void tcp_rtt_handshake_locked(struct tcp_endpoint *endpoint, uint32_t acknowledgement);
static int tcp_retransmit_given_up_locked(struct tcp_endpoint *endpoint, uint64_t now);
static enum tcp_reset_check tcp_reset_check_locked(const struct tcp_endpoint *endpoint, uint32_t sequence);
static int tcp_send_window_update_allowed_locked(const struct tcp_endpoint *endpoint, uint32_t sequence, uint32_t acknowledgement);
static int tcp_probe_fits_locked(const struct tcp_endpoint *endpoint);
static int tcp_persist_applies_locked(const struct tcp_endpoint *endpoint);
static uint64_t tcp_persist_interval_locked(const struct tcp_endpoint *endpoint);
static int tcp_persist_given_up_locked(const struct tcp_endpoint *endpoint, uint64_t now);
static int tcp_maxunack_expired_locked(const struct tcp_endpoint *endpoint, uint64_t now);
static int tcp_timer_idle(const struct tcp_endpoint *endpoint);
static int tcp_timer_due_locked(const struct tcp_endpoint *endpoint, uint64_t now);
static void tcp_persist_leave_locked(struct tcp_endpoint *endpoint);
static int tcp_oldest_fits_window_locked(const struct tcp_endpoint *endpoint);
static uint32_t tcp_syn_offered_mss(const struct tcp_wire *tcp, size_t header_length);
static int tcp_syn_offered_wscale(const struct tcp_wire *tcp, size_t header_length);
static int tcp_syn_offered_sack(const struct tcp_wire *tcp, size_t header_length);
static unsigned tcp_sack_block_add(uint32_t blocks[TCP_SACK_BLOCKS_MAX][2], unsigned count, uint32_t start, uint32_t end, uint32_t acknowledgement);
static unsigned tcp_sack_blocks(struct tcp_endpoint *endpoint, uint32_t blocks[TCP_SACK_BLOCKS_MAX][2], unsigned limit, uint32_t *acknowledgement);
static int tcp_timestamp_option(const struct tcp_wire *tcp, size_t header_length, uint32_t *value, uint32_t *echo);
static uint32_t tcp_timestamp_offset(const struct tcp_endpoint *endpoint);
static uint32_t tcp_timestamp_now(const struct tcp_endpoint *endpoint);
static uint32_t tcp_timestamp_stamp(struct tcp_endpoint *endpoint);
static int tcp_paws_old_locked(const struct tcp_endpoint *endpoint, uint32_t value, uint64_t now);
static int tcp_paws_rejects_locked(struct tcp_endpoint *endpoint, uint32_t sequence, uint32_t value, uint64_t now);
static uint32_t tcp_segment_window_locked(const struct tcp_endpoint *endpoint, const struct tcp_wire *tcp);
static uint32_t tcp_initial_window(uint32_t mss);
static void tcp_start_sending(struct tcp_endpoint *endpoint, uint32_t offered_mss);
static uint32_t tcp_device_mss(const struct net_device *device, int ipv6, int local);
static uint32_t tcp_path_mss(struct tcp_endpoint *endpoint, struct net_device *device, int ipv6);
static uint32_t tcp_path_mss_to(struct net_device *device, int ipv6, uint32_t remote, const struct in6_addr *remote6, unsigned user_mss);
static int tcp_copy_is_jumbo(const struct packet_buf *packet);
static uint32_t tcp_receive_mss(const struct tcp_endpoint *endpoint);
static uint32_t tcp_receive_segment_ceiling(const struct tcp_endpoint *endpoint);
static uint32_t tcp_receive_segment(const struct tcp_endpoint *endpoint);
static void tcp_receive_segment_note_locked(struct tcp_endpoint *endpoint, uint32_t length, uint8_t flags);
static uint32_t tcp_segment_size_locked(const struct tcp_endpoint *endpoint);
static uint32_t tcp_peer_limit_locked(const struct tcp_endpoint *endpoint);
static uint32_t tcp_send_limit_locked(const struct tcp_endpoint *endpoint);
static int tcp_lost_hole_waits_locked(const struct tcp_endpoint *endpoint);
static int tcp_resend_device_waits_locked(const struct tcp_endpoint *endpoint);
static int tcp_entry_is_hole(const struct tcp_pending *entry);
static uint32_t tcp_sack_survey_locked(struct tcp_endpoint *endpoint, unsigned *lowest);
static int tcp_send_room_locked(const struct tcp_endpoint *endpoint, size_t length);
static int tcp_send_buffer_room_locked(const struct tcp_endpoint *endpoint, size_t length);
static unsigned tcp_send_slot(const struct tcp_endpoint *endpoint, unsigned position);
static int tcp_send_ring_wants_locked(const struct tcp_endpoint *endpoint, size_t length);
static int tcp_send_ring_grow(struct tcp_endpoint *endpoint);
static void tcp_send_auto_locked(struct tcp_endpoint *endpoint);
static size_t tcp_send_buffer_locked(const struct tcp_endpoint *endpoint);
static int tcp_nagle_holds_locked(const struct tcp_endpoint *endpoint);
static int tcp_unsent_fits_cwnd_locked(const struct tcp_endpoint *endpoint);
static size_t tcp_tail_room_locked(const struct tcp_endpoint *endpoint);
static void tcp_cwnd_grow_locked(struct tcp_endpoint *endpoint, uint32_t acked);
static void tcp_cwnd_loss_locked(struct tcp_endpoint *endpoint, int timeout, int repeated);
static void tcp_cwnd_usage_reset_locked(struct tcp_endpoint *endpoint);
static int tcp_cwnd_full_locked(const struct tcp_endpoint *endpoint, uint32_t mss);
static void tcp_cwnd_validate_locked(struct tcp_endpoint *endpoint, int sent, int blocked);
static int tcp_cwnd_limited_locked(const struct tcp_endpoint *endpoint);
static void tcp_hystart_reset_locked(struct tcp_endpoint *endpoint);
static void tcp_hystart_ack_locked(struct tcp_endpoint *endpoint, uint32_t acknowledgement, int sampled, uint32_t sample_us);
static void tcp_idle_restart_locked(struct tcp_endpoint *endpoint, uint64_t now);
static uint32_t tcp_pace_interval_us_locked(const struct tcp_endpoint *endpoint, uint32_t bytes);
static uint32_t tcp_pace_wait_us_locked(const struct tcp_endpoint *endpoint, uint32_t now_us);
static void tcp_pace_hold_locked(struct tcp_endpoint *endpoint, uint32_t wait_us, uint64_t now);
static void tcp_pace_note_sent_locked(struct tcp_endpoint *endpoint, uint32_t length, uint32_t now_us);
static uint64_t tcp_cc_now_ms(void);
static void tcp_cubic_grow_locked(struct tcp_endpoint *endpoint, uint32_t acked, uint32_t mss);
static void tcp_cubic_loss_locked(struct tcp_endpoint *endpoint, uint32_t flight, int timeout);
static void tcp_cc_set_locked(struct tcp_endpoint *endpoint, unsigned cc);
static void tcp_ack_delay(struct tcp_endpoint *endpoint, unsigned segments);
static unsigned tcp_ack_owe_locked(struct tcp_endpoint *endpoint, unsigned segments, int *listing);
static void tcp_ack_owed_send(struct tcp_endpoint *endpoint, unsigned owed, int listing);
static int tcp_send_wake_due_locked(const struct tcp_endpoint *endpoint);
static void tcp_recovery_writer_wake(struct tcp_endpoint *endpoint);

/*
 * The ring's copies a caller took off the ring under the socket lock, to
 * free once the lock is released: those it holds the last reference to,
 * chained through their next fields (head), and how many entries it took
 * in all (count), those another holder still had included.
 */
struct tcp_discard {
	struct packet_buf *head;
	unsigned count;
};

static void tcp_retransmit_reset(struct tcp_endpoint *endpoint, struct tcp_discard *discard);
static void tcp_discard_init(struct tcp_discard *discard);
static void tcp_discard_add(struct tcp_discard *discard, struct packet_buf *packet);
static void tcp_discard_free(struct tcp_discard *discard);
static uint32_t tcp_in_flight(const struct tcp_endpoint *endpoint);
static void tcp_retire_acknowledged(struct tcp_endpoint *endpoint, uint32_t acknowledgement, int timestamped, uint32_t echo, struct tcp_discard *discard, uint64_t now);
static int tcp_sack_take_locked(struct tcp_endpoint *endpoint, const struct tcp_wire *tcp, size_t header_length, uint64_t now);
static const uint8_t *tcp_sack_option(const struct tcp_wire *tcp, size_t header_length, unsigned *blocks);
static uint32_t tcp_now_us(void);
static uint64_t tcp_now_us64(void);
static uint32_t tcp_now_ms(void);
#if CONFIG_TCP_TEST_LOSS
static int tcp_test_loss_out(const struct tcp_endpoint *endpoint, uint32_t sequence, uint8_t flags, size_t length);
static int tcp_test_loss_in(uint16_t source_port, uint8_t flags, size_t payload_length);
static int tcp_test_loss_matches_locked(uint16_t remote_port);
static int tcp_test_loss_take_locked(void);
#endif
static int tcp_dsack_present(const struct tcp_wire *tcp, size_t header_length, uint32_t acknowledgement, uint32_t *end);
static int tcp_dsack_covers(const struct tcp_wire *tcp, size_t header_length, uint32_t acknowledgement, uint32_t start, uint32_t end);
static int tcp_tlp_eligible_locked(const struct tcp_endpoint *endpoint);
static void tcp_recovery_enter_locked(struct tcp_endpoint *endpoint, int duplicates);
static void tcp_recovery_resent_locked(struct tcp_endpoint *endpoint, uint32_t length);
static uint32_t tcp_sack_pipe_locked(const struct tcp_endpoint *endpoint);
static void tcp_prr_ack_locked(struct tcp_endpoint *endpoint, uint32_t delivered);
static void tcp_undo_dsack_locked(struct tcp_endpoint *endpoint, uint32_t end);
static void tcp_undo_try_locked(struct tcp_endpoint *endpoint);
static void tcp_undo_locked(struct tcp_endpoint *endpoint);
static int tcp_frto_ack_locked(struct tcp_endpoint *endpoint, uint32_t acknowledgement, int moved, uint64_t now);
static void tcp_frto_fall_back_locked(struct tcp_endpoint *endpoint, uint64_t now);
static void tcp_eifel_resend_locked(struct tcp_endpoint *endpoint, uint32_t end);
static int tcp_eifel_ack_locked(struct tcp_endpoint *endpoint, uint32_t acknowledgement, int timestamped, uint32_t echo, uint64_t now);
static uint8_t tcp_ecn_output_flags(struct tcp_endpoint *endpoint, uint8_t flags, int pure, int *ae);
static uint8_t tcp_ecn_cwr_take_locked(struct tcp_endpoint *endpoint, uint8_t flags, size_t length, int resend);
static void tcp_ecn_accurate_start_locked(struct tcp_endpoint *endpoint);
static void tcp_ecn_passive_syn(struct tcp_endpoint *child, unsigned offer);
static void tcp_ecn_syn_ack_locked(struct tcp_endpoint *endpoint, uint8_t flags, int ae, unsigned field);
static void tcp_ecn_handshake_ack_locked(struct tcp_endpoint *endpoint, unsigned ace);
static int tcp_ecn_receive_locked(struct tcp_endpoint *endpoint, unsigned field, uint8_t flags, size_t payload, unsigned segments);
static void tcp_ecn_ack_locked(struct tcp_endpoint *endpoint, uint8_t flags, unsigned ace, uint32_t delivered, unsigned have, const uint32_t *fields);
static int tcp_ecn_react_locked(struct tcp_endpoint *endpoint);
static uint8_t tcp_ace_flags(unsigned ace, int *ae);
static uint32_t tcp_rate_in_flight_locked(const struct tcp_endpoint *endpoint);
static void tcp_rate_sent_locked(struct tcp_endpoint *endpoint, struct tcp_pending *entry);
static void tcp_rate_delivered_locked(struct tcp_endpoint *endpoint, const struct tcp_pending *entry, uint32_t now_us);
static void tcp_rate_lost_locked(struct tcp_endpoint *endpoint, const struct tcp_pending *entry);
static void tcp_rate_check_app_limited_locked(struct tcp_endpoint *endpoint);
static void tcp_rate_ack_locked(struct tcp_endpoint *endpoint, uint64_t prior_delivered);
static void tcp_bbr_start_locked(struct tcp_endpoint *endpoint);
static unsigned tcp_accecn_option(const struct tcp_wire *tcp, size_t header_length, uint32_t *fields, int *sack);
static int tcp_sack_oldest_lost_locked(const struct tcp_endpoint *endpoint);
static void tcp_rack_note_delivered_locked(struct tcp_endpoint *endpoint, const struct tcp_pending *entry);
static int tcp_rack_detect_locked(struct tcp_endpoint *endpoint, int dsack, uint64_t now_tick);
static void tcp_rack_dsack_locked(struct tcp_endpoint *endpoint, int dsack);
static uint32_t tcp_rack_reo_wnd_locked(const struct tcp_endpoint *endpoint);
static int tcp_rack_timer_locked(struct tcp_endpoint *endpoint, uint64_t now);
static void tcp_tlp_arm_locked(struct tcp_endpoint *endpoint, uint64_t now);
static void tcp_tlp_retry_locked(struct tcp_endpoint *endpoint, enum tcp_refusal refusal, uint64_t now);
static int tcp_tlp_take_locked(struct tcp_endpoint *endpoint, uint64_t now, uint8_t *payload, uint32_t *sequence, uint8_t *flags, size_t *length);
static void tcp_tlp_ack_locked(struct tcp_endpoint *endpoint, uint32_t acknowledgement, uint32_t previous_unacknowledged, int sack_new, int dsack);
static void tcp_tlp_reduce_locked(struct tcp_endpoint *endpoint);
static void tcp_sack_clear_locked(struct tcp_endpoint *endpoint, int sacked);
static void tcp_sack_resend(struct tcp_endpoint *endpoint);
static void tcp_retransmit_clear(struct tcp_endpoint *endpoint);
static void tcp_reorder_keep(struct tcp_endpoint *endpoint, struct packet_buf **packet, uint32_t sequence);
static void tcp_reorder_drain(struct tcp_endpoint *endpoint, int discard, uint64_t now);
static void tcp_reorder_free(struct tcp_endpoint *endpoint);
static void tcp_connect_cancel_locked(struct tcp_endpoint *endpoint, uint32_t generation, struct tcp_discard *discard);
static int tcp_send_reliable(struct tcp_endpoint *endpoint, uint8_t flags, const void *data, const struct uaccess_pin *pin, size_t pin_offset, size_t length);
static ssize_t tcp_send_bytes(struct socket *socket, const void *buffer, const struct uaccess_pin *pin, size_t pin_offset, size_t length, int flags);
static ssize_t tcp_send_pinned(struct socket *socket, const struct uaccess_pin *pin, size_t offset, size_t length, int flags);
static int tcp_bind(struct socket *socket, const struct sockaddr *address, socklen_t length);
static int tcp_listen(struct socket *socket, int backlog);
static int tcp_accept(struct socket *socket, struct socket **result, struct sockaddr *address, socklen_t *length, unsigned io_flags);
static int tcp_connect(struct socket *socket, const struct sockaddr *address, socklen_t length, unsigned io_flags);
static ssize_t tcp_sendto(struct socket *socket, const void *buffer, size_t length, int flags, const struct sockaddr *address, socklen_t address_length);
static ssize_t tcp_recvfrom(struct socket *socket, void *buffer, size_t length, int flags, struct sockaddr *address, socklen_t *address_length);
static ssize_t tcp_recv_user(struct socket *socket, uintptr_t address, size_t length, int flags);
static int tcp_receive_at_end(const struct tcp_endpoint *endpoint);
static void tcp_receive_room_told(struct tcp_endpoint *endpoint);
static uint32_t tcp_receive_window(struct tcp_endpoint *endpoint);
static uint32_t tcp_receive_offered(const struct tcp_endpoint *endpoint);
static uint32_t tcp_receive_sws_step(const struct tcp_endpoint *endpoint);
static unsigned tcp_receive_extra_take(unsigned wanted);
static void tcp_receive_extra_give(unsigned count);
static unsigned tcp_receive_packets_set_locked(struct tcp_endpoint *endpoint, unsigned packets);
static int tcp_receive_clock_us(uint64_t *now_us);
static void tcp_receive_tune_start_locked(struct tcp_endpoint *endpoint, uint64_t now_us);
static void tcp_receive_tune_locked(struct tcp_endpoint *endpoint);
static void tcp_buffer_changed(struct socket *socket, int option);
static int tcp_reset_error_locked(const struct tcp_endpoint *endpoint, uint8_t flags, uint32_t acknowledgement);
static void tcp_send_reset(const struct tcp_segment_addresses *addresses, const struct tcp_wire *segment, size_t payload_length);
static void tcp_send_reset6(const struct tcp_segment_addresses *addresses, struct packet_buf *packet);
static int tcp_shutdown(struct socket *socket, int how);
static int tcp_getsockname(struct socket *socket, struct sockaddr *address, socklen_t *length);
static int tcp_getpeername(struct socket *socket, struct sockaddr *address, socklen_t *length);
static void tcp_close(struct socket *socket);
static void tcp_close_drain(struct tcp_endpoint *endpoint, enum tcp_drain until);
static void tcp_endpoint_close(struct socket *socket);
static void tcp_receive_discard(struct tcp_endpoint *endpoint);
static int tcp_orphan_closing(enum tcp_state state);
static int tcp_time_wait_slot_take(void);
static void tcp_time_wait_slot_give(void);
static void tcp_time_wait_enter_locked(struct tcp_endpoint *endpoint, uint64_t now);
static void tcp_fin_wait_2_enter_locked(struct tcp_endpoint *endpoint, uint64_t now);
static int tcp_close_deadline_expire_locked(struct tcp_endpoint *endpoint, uint64_t now);
static int tcp_orphan_settle_locked(struct tcp_endpoint *endpoint);
static void tcp_orphan_release(struct tcp_endpoint *endpoint);
static int tcp_poll(struct socket *socket, short events, short *revents);
static int tcp_setsockopt(struct socket *socket, int level, int option, const void *value, socklen_t length);
static int tcp_getsockopt(struct socket *socket, int level, int option, void *value, socklen_t *length);
static void tcp_keepalive_changed(struct socket *socket);
static void tcp_keepalive_arm_locked(struct tcp_endpoint *endpoint, uint64_t now);
static int tcp_keepalive_set(struct tcp_endpoint *endpoint, int option, int requested);
static int tcp_keepalive_get(struct tcp_endpoint *endpoint, int option);
static struct tcp_endpoint * tcp_lookup(const struct tcp_segment_addresses *addresses, uint16_t source_port, uint16_t destination_port);
static int tcp_connection_matches(const struct tcp_endpoint *endpoint, const struct tcp_segment_addresses *addresses, uint16_t source_port, uint16_t destination_port);
static int tcp_listener_matches(const struct tcp_endpoint *endpoint, const struct tcp_segment_addresses *addresses, uint16_t destination_port);
static struct tcp_endpoint * tcp_passive_syn(struct tcp_endpoint *listener, const struct tcp_segment_addresses *addresses, uint16_t source_port, const struct tcp_syn_offer *offer, struct packet_buf **packet);
static void tcp_child_inherit_locked(struct tcp_endpoint *child, struct tcp_endpoint *listener, const struct tcp_segment_addresses *addresses, uint16_t source_port, const struct tcp_syn_offer *offer);
static int tcp_fastopen_option(const struct tcp_wire *tcp, size_t header_length, uint8_t cookie[TCP_FASTOPEN_MAX_COOKIE_LEN], uint8_t *cookie_length);
static int tcp_fastopen_set(struct tcp_endpoint *endpoint, const void *value, socklen_t length);
static int tcp_fastopen_cache_lookup(struct tcp_endpoint *endpoint, uint8_t cookie[TCP_FASTOPEN_MAX_COOKIE_LEN], uint8_t *cookie_length, uint32_t *mss);
static void tcp_fastopen_cache_update(struct tcp_endpoint *endpoint, const uint8_t *cookie, uint8_t cookie_length, uint32_t mss, int disable);
static struct tcp_fastopen_server * tcp_fastopen_cache_find_locked(struct tcp_endpoint *endpoint);
static ssize_t tcp_fastopen_sendto(struct tcp_endpoint *endpoint, const void *buffer, size_t length, int flags, const struct sockaddr *address, socklen_t address_length);
static int tcp_connect_start(struct tcp_endpoint *endpoint, const struct sockaddr *address, socklen_t length, const void *data, size_t data_length, uint32_t *started);
static uint32_t tcp_fastopen_own_mss(struct tcp_endpoint *endpoint);
static void tcp_fastopen_unsend_locked(struct tcp_endpoint *endpoint);
static int tcp_fastopen_server_cookie(const struct tcp_segment_addresses *addresses, const struct tcp_syn_offer *offer, uint8_t cookie[TCP_FASTOPEN_COOKIE_BYTES]);
static void tcp_fastopen_address_cookie(const uint8_t key[TCP_SIPHASH_KEY_BYTES], const struct tcp_segment_addresses *addresses, uint8_t cookie[TCP_FASTOPEN_COOKIE_BYTES]);
static int tcp_fastopen_pending_take(void);
static void tcp_fastopen_pending_give_locked(struct tcp_endpoint *endpoint);
static uint32_t tcp_syncookie_count_now(void);
static uint32_t tcp_syncookie_window(struct tcp_endpoint *listener);
static int tcp_syncookie_route(const struct tcp_segment_addresses *addresses, struct tcp_endpoint *listener, struct net_device **device, uint32_t *mss);
static void tcp_syncookie_send(struct tcp_endpoint *listener, const struct tcp_segment_addresses *addresses, uint16_t source_port, const struct tcp_syn_offer *offer);
static unsigned tcp_syncookie_ecn(const struct tcp_syn_offer *offer, uint8_t *flags, int *ae);
static int tcp_syncookie_ack(struct tcp_endpoint *listener, const struct tcp_segment_addresses *addresses, const struct tcp_wire *segment, size_t header_length, struct packet_buf **packet, unsigned ace);
static void tcp_child_addresses(struct tcp_endpoint *child, const struct tcp_endpoint *listener, const struct tcp_segment_addresses *addresses);
static int tcp_input(struct packet_buf *packet, uint32_t source, uint32_t destination);
static int tcp6_input(struct packet_buf *packet, const struct in6_addr *source, const struct in6_addr *destination);
static int tcp_segment_input(struct packet_buf *packet, const struct tcp_segment_addresses *addresses);
static int tcp_input_fast(struct tcp_endpoint *endpoint, struct packet_buf *packet, const struct tcp_wire *tcp, const struct tcp_input_facts *facts);
static int tcp_input_fast_takes_locked(const struct tcp_endpoint *endpoint, const struct tcp_wire *tcp, const struct tcp_input_facts *facts);
static size_t tcp_input_fast_queue_locked(struct tcp_endpoint *endpoint, struct packet_buf *packet, struct packet_buf **spent, unsigned *refused);
static int tcp_gro_split_input(struct packet_buf *packet, const struct tcp_segment_addresses *addresses);
static int tcp_enqueue_merged(struct tcp_endpoint *endpoint, struct packet_buf *packet, size_t *bytes, unsigned *refused);
static int tcp6_route(struct tcp_endpoint *endpoint, struct net_device **device, struct in6_addr *source);
static int tcp6_route_cached(struct tcp_endpoint *endpoint, struct net_device **device, struct in6_addr *source, struct ipv6_way *way);
static void tcp6_route_remember(struct tcp_endpoint *endpoint, struct net_device *device, unsigned long generation);

static const struct socket_ops tcp_ops = {
	.bind = tcp_bind,
	.connect = tcp_connect,
	.listen = tcp_listen,
	.accept = tcp_accept,
	.sendto = tcp_sendto,
	.send_pinned = tcp_send_pinned,
	.recvfrom = tcp_recvfrom,
	.recv_user = tcp_recv_user,
	.shutdown = tcp_shutdown,
	.getsockname = tcp_getsockname,
	.getpeername = tcp_getpeername,
	.ioctl = inet_socket_ioctl,
	.poll = tcp_poll,
	.close = tcp_close,
	.endpoint_close = tcp_endpoint_close,
	.buffer_changed = tcp_buffer_changed,
	.setsockopt = tcp_setsockopt,
	.getsockopt = tcp_getsockopt,
	.keepalive_changed = tcp_keepalive_changed,
};

/*
 * Creates a closed TCP socket and registers it.
 */
int
tcp_socket_create(
	int protocol,
	struct socket **result)
{
	struct tcp_endpoint *endpoint;
	unsigned long irq;

	/* Rejects a missing result or a protocol other than TCP. */
	if (result == NULL || (protocol != 0 && protocol != IPPROTO_TCP))
		return EPROTONOSUPPORT;

	/* Allocates the endpoint and links it into the registry. */
	endpoint = kern_calloc(1, sizeof(*endpoint));
	if (endpoint == NULL)
		return ENOMEM;

	/* Its ring of queued segments, at the starting size. */
	endpoint->tcp.send_queue = kern_calloc(TCP_SEND_QUEUE_START, sizeof(*endpoint->tcp.send_queue));
	if (endpoint->tcp.send_queue == NULL) {
		kern_free(endpoint);
		return ENOMEM;
	}

	/* The ring holds this many segments until a full ring grows it. */
	endpoint->tcp.send_capacity = TCP_SEND_QUEUE_START;

	/* The lock that keeps its segments in order on their way to the device. */
	(void)mutex_init(&endpoint->tcp.output_lock, LOCK_RANK_SOCKET, "tcp output");

	inet_socket_object_init(&endpoint->tcp.inet, SOCK_STREAM, IPPROTO_TCP,
	    &tcp_ops);
	endpoint->tcp.state = TCP_CLOSED;

	/*
	 * Its receive queue takes the packets the window it offers counts, and
	 * the bytes of its buffer, which grows by itself where the pool has
	 * room until SO_RCVBUF sets one.
	 */
	endpoint->tcp.inet.socket.receive_packet_limit = TCP_RECEIVE_PACKETS;
	endpoint->tcp.inet.socket.receive_hiwat_bytes = TCP_RECEIVE_BUFFER;
	endpoint->tcp.inet.socket.buffer_max_bytes = TCP_BUFFER_MAX;
	endpoint->tcp.receive_auto = (uint8_t)TCP_RECEIVE_AUTO;

	/* Its send buffer, which grows with the congestion window until SO_SNDBUF sets one. */
	endpoint->tcp.inet.socket.send_hiwat_bytes = TCP_SEND_BUFFER;
	endpoint->tcp.send_auto = (uint8_t)TCP_SEND_AUTO;

	/* The system's TCP_MAXUNACKTIME. */
	endpoint->tcp.maxunack_seconds = CONFIG_TCP_MAXUNACKTIME_MS / 1000U;
	endpoint->tcp.maxunack = kern_ms_to_ticks(CONFIG_TCP_MAXUNACKTIME_MS);

	/* The system's congestion control, net.tcp.congestion. */
	endpoint->tcp.cc = tcp_cc_default();

	/*
	 * The system's idle probing, which TCP_KEEPIDLE, TCP_KEEPINTVL and
	 * TCP_KEEPCNT change for the socket.
	 */
	endpoint->tcp.keepalive_idle = kern_ms_to_ticks((uint64_t)CONFIG_TCP_KEEPALIVE_IDLE_MS);
	endpoint->tcp.keepalive_idle_ms = CONFIG_TCP_KEEPALIVE_IDLE_MS;
	endpoint->tcp.keepalive_interval = kern_ms_to_ticks((uint64_t)CONFIG_TCP_KEEPALIVE_INTERVAL_MS);
	endpoint->tcp.keepalive_interval_ms = CONFIG_TCP_KEEPALIVE_INTERVAL_MS;
	endpoint->tcp.keepalive_count = CONFIG_TCP_KEEPALIVE_COUNT;

	/* Puts the socket in the registry of sockets. */
	irq = spin_lock_irqsave(&tcp_registry_lock);

	endpoint->next = tcp_sockets;
	tcp_sockets = endpoint;

	spin_unlock_irqrestore(&tcp_registry_lock, irq);

	*result = &endpoint->tcp.inet.socket;

	/* Reports the created socket. */
	return 0;
}

/*
 * Initializes the TCP registry and registers the input handler.
 */
int
tcp_init(
	void)
{
	int error;
	const char *line;

	tcp_sockets = NULL;
	tcp_lookup_last = NULL;
	next_ephemeral = TCP_EPHEMERAL_FIRST;
	spin_init(&tcp_registry_lock, LOCK_RANK_SOCKET_REGISTRY,
	    "TCP socket registry");
	spin_init(&tcp_ack_lock, LOCK_RANK_NETWORK, "TCP delayed acknowledgements");
	spin_init(&tcp_fastopen_lock, LOCK_RANK_NETWORK, "TCP Fast Open");
	tcp_ack_head = NULL;
#if CONFIG_TCP_TEST_LOSS
	spin_init(&tcp_test_loss_lock, LOCK_RANK_NETWORK, "TCP test loss");
#endif

	/* Makes the secret key the initial sequence numbers are hashed with. */
	tcp_isn_key_init();

	/* TCP Small Queues as the boot tokens choose. */
	line = kern_boot_handoff("boot.command-line");
	tcp_tsq_mode = tcp_tsq_mode_of(line);

	/* Announces the mode of TCP small queues. */
	if (tcp_tsq_mode == TCP_TSQ_MODE_ON)
		kern_logf("tcp: TCP small queues on\n");
	else
		kern_logf("tcp: TCP small queues off\n");

	/* Reports why the registration failed. */
	error = ipv4_protocol_register(IPPROTO_TCP, tcp_input);
	if (error != 0)
		return error;

	/* And from IPv6. */
	error = ipv6_protocol_register(IPPROTO_TCP, tcp6_input);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Decides what an expired idle probe means for one socket.
 *
 * The caller holds the socket lock.  Returns 1 when a probe should be sent,
 * -1 when the peer has failed to answer every probe allowed, and 0 when the
 * socket no longer needs one.
 */
static int
tcp_keepalive_expire_locked(
	struct tcp_endpoint *endpoint,
	uint64_t now)
{
	/* Stops probing a connection that is no longer established. */
	if (endpoint->tcp.inet.socket.keepalive == 0 ||
	    endpoint->tcp.state != TCP_ESTABLISHED) {
		endpoint->tcp.keepalive_deadline = 0;
		endpoint->tcp.keepalive_probes = 0;
		return 0;
	}

	/* Declares the peer unreachable once every probe went unanswered. */
	if (endpoint->tcp.keepalive_probes >= endpoint->tcp.keepalive_count) {
		endpoint->tcp.keepalive_deadline = 0;
		endpoint->tcp.keepalive_probes = 0;
		endpoint->tcp.state = TCP_CLOSED;
		endpoint->tcp.active_connect_generation = 0;
		endpoint->tcp.connect_wait_deadline = 0;
		return -1;
	}

	/* Schedules the next probe and asks for this one. */
	endpoint->tcp.keepalive_probes++;
	endpoint->tcp.keepalive_deadline = now + endpoint->tcp.keepalive_interval;
	return 1;
}

/*
 * Takes an ICMPv6 error about a segment this host sent: a
 * refusal (port unreachable) ends a connect still sending its SYN, as a
 * reset would; the other errors are soft (RFC 1122 section 4.2.3.9) and
 * leave the connection to its timers.
 */
void
tcp6_error(
	const struct in6_addr *source,
	const struct in6_addr *destination,
	uint16_t source_port,
	uint16_t destination_port,
	int error)
{
	struct tcp_segment_addresses addresses;
	struct tcp_endpoint *endpoint;
	struct tcp_discard retransmit;
	unsigned long socket_irq;
	int refused;

	/* Only a refusal is a hard error. */
	if (error != ECONNREFUSED)
		return;

	/* The connection the segment went from, found as its answer would be. */
	kern_memset(&addresses, 0, sizeof(addresses));
	addresses.family = AF_INET6;
	addresses.source6 = *destination;
	addresses.destination6 = *source;
	endpoint = tcp_lookup(&addresses, destination_port, source_port);
	if (endpoint == NULL)
		return;

	/* A connect still sending its SYN is refused. */
	tcp_discard_init(&retransmit);
	socket_irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

	refused = 0;
	if (endpoint->tcp.state == TCP_SYN_SENT) {
		tcp_retransmit_reset(endpoint, &retransmit);
		endpoint->tcp.state = TCP_CLOSED;
		endpoint->tcp.active_connect_generation = 0;
		endpoint->tcp.connect_wait_deadline = 0;
		tcp_forget_peer(endpoint);
		refused = 1;
	}

	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);

	/* The connect hears of it. */
	tcp_discard_free(&retransmit);
	if (refused) {
		socket_set_error(&endpoint->tcp.inet.socket, ECONNREFUSED);
		socket_wake_connect(&endpoint->tcp.inet.socket);
	}
	socket_release(&endpoint->tcp.inet.socket);
}

/*
 * Falls back to TCP_BLACKHOLE_MSS when the oldest segment, of length
 * bytes, timed out the second time in a row, the timer's resend before it
 * having left the host (net.tcp.pmtud_blackhole):
 * a path that drops packets larger than its MTU and sends no ICMP message
 * to say so (a firewall that drops them, a tunnel) would otherwise lose
 * every full-sized segment until the connection gives up.  Only a segment
 * the connection's size filled, past the handshake, and a size larger
 * than the fallback; the timeout's resend that follows is cut to it
 * (tcp_send_segment_cut), as are the segments sent after.  It stays for
 * the connection (Linux's net.ipv4.tcp_mtu_probing = 1 also stays, until
 * it probes upward).  Counted as a path MTU change.  The caller holds the
 * socket lock.
 */
static void
tcp_blackhole_check_locked(
	struct tcp_endpoint *endpoint,
	size_t length)
{
	uint32_t mss;

	/* Switched off, or not the second timeout in a row of the same oldest segment. */
	if (tcp_pmtud_blackhole_enabled == 0)
		return;
	if (endpoint->tcp.blackhole_resends < TCP_BLACKHOLE_RESENDS)
		return;

	/* A SYN carries no full-sized segment. */
	if (endpoint->tcp.state == TCP_SYN_SENT || endpoint->tcp.state == TCP_SYN_RECEIVED)
		return;

	/* The fallback, less the timestamps option the segments carry. */
	mss = TCP_BLACKHOLE_MSS;
	if (endpoint->tcp.ts_on != 0)
		mss -= TCP_TIMESTAMP_BYTES;

	/* Only a connection whose segments are larger, and a segment that filled one. */
	if (endpoint->tcp.send_mss <= mss || length < endpoint->tcp.send_mss)
		return;

	/* The connection's segments fall to the fallback. */
	endpoint->tcp.send_mss = mss;
	endpoint->tcp.counters.pmtu_changes++;
}

/*
 * Cuts one connection's segments to a path's new segment size, mss (less
 * the timestamps option when the connection uses it), when they are
 * larger, and counts the change (pmtu_changes).  The entries already sent
 * that are larger, which the path dropped, go again at once, cut, as
 * Linux's simple retransmit has them: they are unsent again from the first
 * of them, so the output retry sends them in order, and they are not a
 * loss the congestion window answers.  Entries queued larger than the new
 * size are cut when they are sent (tcp_send_segment_cut).  Reports whether
 * the network worker has segments to send.  The caller holds the socket
 * lock.
 */
static int
tcp_path_mss_lower_locked(
	struct tcp_endpoint *endpoint,
	uint32_t mss)
{
	struct tcp_pending *entry;
	unsigned index;
	unsigned slot;
	unsigned sent;
	uint32_t endpoint_mss;
	int wake;

	/* The size less the timestamps option, when the connection's segments carry it. */
	endpoint_mss = mss;
	if (endpoint->tcp.ts_on != 0)
		endpoint_mss -= TCP_TIMESTAMP_BYTES;

	/* Only a connection whose segments are larger. */
	if (endpoint->tcp.send_mss == 0 || endpoint->tcp.send_mss <= endpoint_mss)
		return 0;

	/* The connection's segments are cut to the new size. */
	endpoint->tcp.send_mss = endpoint_mss;
	endpoint->tcp.counters.pmtu_changes++;

	/*
	 * The first entry sent that is larger, and every one after it,
	 * unsent again, unless a thread is sending them now (it cuts the
	 * rest; the timer resends the oldest).
	 */
	sent = tcp_sent_count_locked(endpoint);
	for (index = 0; index < sent; index++) {
		slot = tcp_send_slot(endpoint, index);
		entry = &endpoint->tcp.send_queue[slot];
		if (entry->length > endpoint_mss)
			break;
	}

	/*
	 * An oldest entry the peer acknowledged a part of stays sent: what is
	 * left of it goes from SND.UNA at once, cut, as the timer's resend,
	 * and the entries after it are unsent again.  The sent end never
	 * falls before SND.UNA.
	 */
	wake = 0;
	if (index == 0 && index < sent && endpoint->tcp.send_flushing == 0 &&
	    tcp_sequence_before(endpoint->tcp.send_queue[endpoint->tcp.send_first].sequence, endpoint->tcp.send_unacknowledged)) {
		index = 1;
		endpoint->tcp.retransmit_immediate = TCP_IMMEDIATE_PROBE;
		endpoint->tcp.retransmit_deadline = sched_ticks();
		wake = 1;
	}

	/* Unsends the entries from the first larger one, or has the timer probe with it. */
	if (index < sent && endpoint->tcp.send_flushing == 0) {
		for (slot = index; slot < sent; slot++)
			endpoint->tcp.send_queue[tcp_send_slot(endpoint, slot)].rewound = 1;

		/* Counts the rewound entries as unsent. */
		endpoint->tcp.send_unsent = endpoint->tcp.send_count - index;
		if (index == 0) {
			endpoint->tcp.retransmit_deadline = 0;
			endpoint->tcp.retransmit_count = 0;
			endpoint->tcp.retransmit_since = 0;
			endpoint->tcp.retransmit_refused = 0;
			endpoint->tcp.retransmit_immediate = 0;
			endpoint->tcp.persist = 0;
			endpoint->tcp.persist_shift = 0;
		}

		/* The output retry runs at once, on the next pass. */
		endpoint->tcp.output_retry_on_pass = 1;
		endpoint->tcp.output_retry_deadline = sched_ticks();
		wake = 1;
	} else if (index < sent && index == 0) {
		endpoint->tcp.retransmit_immediate = TCP_IMMEDIATE_PROBE;
		endpoint->tcp.retransmit_deadline = sched_ticks();
		wake = 1;
	}

	/* The window's use is measured afresh in the smaller segments. */
	tcp_cwnd_usage_reset_locked(endpoint);

	/* Reports whether the worker has work. */
	return wake;
}

/*
 * Takes a Packet Too Big for a destination (RFC 8201 section 4): each
 * connection to it whose segments the new path MTU no longer carries cuts
 * them to it (never under IPv6's minimum), as tcp_path_mss_lower_locked
 * does.
 */
void
tcp6_path_mtu_lowered(
	const struct in6_addr *destination,
	unsigned mtu)
{
	struct tcp_endpoint *endpoint;
	unsigned long irq;
	unsigned long socket_irq;
	uint32_t mss;
	int ipv6;
	int same;
	int wake;
	int work;

	/* The segment size the path carries. */
	if (mtu < IPV6_MINIMUM_MTU)
		mtu = IPV6_MINIMUM_MTU;
	mss = mtu - TCP_HEADERS6;

	/* Every connection to the destination over IPv6. */
	wake = 0;
	irq = spin_lock_irqsave(&tcp_registry_lock);

	for (endpoint = tcp_sockets; endpoint != NULL; endpoint = endpoint->next) {
		/* Only a connection that speaks IPv6 to the destination. */
		ipv6 = inet_socket_speaks_ipv6(&endpoint->tcp.inet);
		if (!ipv6)
			continue;
		same = in6_equal(&endpoint->tcp.inet.remote6, destination);
		if (!same)
			continue;

		/* Cuts its segments, holding the connection still meanwhile. */
		socket_irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

		work = tcp_path_mss_lower_locked(endpoint, mss);
		if (work)
			wake = 1;

		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);
	}

	spin_unlock_irqrestore(&tcp_registry_lock, irq);

	/* The worker sends them. */
	if (wake)
		net_worker_wakeup();
}

/*
 * Tells whether an ICMP fragmentation needed that quotes a segment this
 * host sent (its addresses, ports and sequence number) answers one of a
 * connection's: one whose peer and ports it names, that is past its
 * handshake, and whose unacknowledged data the sequence number falls in
 * (SND.UNA <= SEG.SEQ < SND.NXT, RFC 5927 section 4.1; SND.NXT here the
 * most ever sent, send_max, as BSD checks against snd_max, since a
 * timeout's go-back-N sets the next to send back), so that a forged
 * message, which cannot know it, does not shrink the connection's
 * segments.  Also no when net.tcp.pmtud is off.
 */
int
tcp4_path_mtu_quotes_segment(
	uint32_t source,
	uint32_t destination,
	uint16_t source_port,
	uint16_t destination_port,
	uint32_t sequence)
{
	struct tcp_segment_addresses addresses;
	struct tcp_endpoint *endpoint;
	unsigned long irq;
	int quoted;

	/* Ignored altogether when switched off. */
	if (tcp_pmtud_enabled == 0)
		return 0;

	/*
	 * The connection the quoted segment left, found as a segment from its
	 * peer would find it: the addresses and ports the other way round.
	 */
	kern_memset(&addresses, 0, sizeof(addresses));
	addresses.family = AF_INET;
	addresses.source = destination;
	addresses.destination = source;
	endpoint = tcp_lookup(&addresses, destination_port, source_port);
	if (endpoint == NULL)
		return 0;

	/* A synchronized connection whose unacknowledged data holds the sequence number. */
	irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

	quoted = 0;
	if (endpoint->tcp.state != TCP_LISTEN &&
	    endpoint->tcp.state != TCP_CLOSED &&
	    endpoint->tcp.state != TCP_SYN_SENT &&
	    endpoint->tcp.state != TCP_SYN_RECEIVED &&
	    sequence - endpoint->tcp.send_unacknowledged < endpoint->tcp.send_max - endpoint->tcp.send_unacknowledged)
		quoted = 1;

	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);
	socket_release(&endpoint->tcp.inet.socket);

	/* Reports whether the message is the connection's. */
	return quoted;
}

/*
 * Takes a fragmentation needed for an IPv4 destination (RFC 1191 section
 * 6.1), which icmp.c has checked (tcp4_path_mtu_quotes_segment) and kept:
 * each connection to the destination whose segments the new path MTU no
 * longer carries cuts them to it, as tcp_path_mss_lower_locked does.
 */
void
tcp4_path_mtu_lowered(
	uint32_t destination,
	unsigned mtu)
{
	struct tcp_endpoint *endpoint;
	unsigned long irq;
	unsigned long socket_irq;
	uint32_t mss;
	int accepts;
	int wake;
	int work;

	/* The segment size the path carries (icmp.c keeps the MTU above the headers). */
	if (mtu <= TCP_HEADERS + TCP_TIMESTAMP_BYTES)
		return;

	/* The segment size the headers leave. */
	mss = mtu - TCP_HEADERS;

	/* Every connection to the destination over IPv4. */
	wake = 0;
	irq = spin_lock_irqsave(&tcp_registry_lock);

	for (endpoint = tcp_sockets; endpoint != NULL; endpoint = endpoint->next) {
		/* Only a connection that speaks IPv4 to the destination. */
		accepts = inet_socket_accepts_ipv4(&endpoint->tcp.inet);
		if (!accepts)
			continue;

		/* Only the connections to the destination. */
		if (endpoint->tcp.inet.remote_address != destination)
			continue;

		/* Cuts its segments, holding the connection still meanwhile. */
		socket_irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

		work = 0;
		if (endpoint->tcp.state != TCP_LISTEN && endpoint->tcp.state != TCP_CLOSED)
			work = tcp_path_mss_lower_locked(endpoint, mss);

		/* Wakes the worker when a connection cut its segments. */
		if (work)
			wake = 1;

		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);
	}

	spin_unlock_irqrestore(&tcp_registry_lock, irq);

	/* The worker sends them. */
	if (wake)
		net_worker_wakeup();
}

/*
 * Tells whether a Packet Too Big that quotes a segment this host sent (its
 * addresses, ports and sequence number) answers one of a connection's: one
 * whose peer and ports it names, that is past its handshake, and whose
 * unacknowledged data the sequence number falls in (SND.UNA <= SEG.SEQ <
 * SND.NXT, RFC 5927 section 4.1; SND.NXT here the most ever sent,
 * send_max, as BSD checks against snd_max, since a timeout's go-back-N
 * sets the next to send back).  An IPv6 path does not fragment, so
 * net.tcp.pmtud is an IPv4 switch and is not checked here.
 */
int
tcp6_path_mtu_quotes_segment(
	const struct in6_addr *source,
	const struct in6_addr *destination,
	uint16_t source_port,
	uint16_t destination_port,
	uint32_t sequence)
{
	struct tcp_segment_addresses addresses;
	struct tcp_endpoint *endpoint;
	unsigned long irq;
	int quoted;

	/*
	 * The connection the quoted segment left, found as a segment from its
	 * peer would find it: the addresses and ports the other way round.
	 */
	kern_memset(&addresses, 0, sizeof(addresses));
	addresses.family = AF_INET6;
	addresses.source6 = *destination;
	addresses.destination6 = *source;
	endpoint = tcp_lookup(&addresses, destination_port, source_port);
	if (endpoint == NULL)
		return 0;

	/* A synchronized connection whose unacknowledged data holds the sequence number. */
	irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

	quoted = 0;
	if (endpoint->tcp.state != TCP_LISTEN &&
	    endpoint->tcp.state != TCP_CLOSED &&
	    endpoint->tcp.state != TCP_SYN_SENT &&
	    endpoint->tcp.state != TCP_SYN_RECEIVED &&
	    sequence - endpoint->tcp.send_unacknowledged < endpoint->tcp.send_max - endpoint->tcp.send_unacknowledged)
		quoted = 1;

	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);
	socket_release(&endpoint->tcp.inet.socket);

	/* Reports that no synchronized connection owns the quoted sequence number. */
	if (!quoted)
		return 0;

	/* Succeeded: the quoted segment lies in the connection's unacknowledged data. */
	return 1;
}

/*
 * The payload of a segment the timer pass resends or sends late, copied
 * out of the ring so that it is sent with the socket lock released.  The
 * network worker is the one thread that runs the pass, and a jumbo
 * segment's payload is too large for its stack.
 */
static uint8_t tcp_timer_payload[TCP_SEGMENT_MAX_JUMBO];

/*
 * Asks the network worker for another pass of tcp_timer_run() before it
 * sleeps: an acknowledgement made an immediate resend or output due.
 * Safe from any context; the flag is cleared when the pass starts.
 */
void
tcp_timer_pass_request(
	void)
{
	/* Publishes the request, then keeps the worker from sleeping past it. */
	atomic_store_release(&tcp_pass_wanted, 1U);
	net_worker_wakeup();
}

/* Tells whether a pass was asked for since the last one started. */
int
tcp_timer_pass_wanted(
	void)
{
	return atomic_load_acquire(&tcp_pass_wanted) != 0;
}

/*
 * Retransmits expired segments, abandoning attempts that failed too often.
 *
 * Each pass also sends what the device or the packet pool refused before,
 * once its retry is due; the network worker runs a pass after
 * each device's transmit completion as well as at its deadlines.  A
 * connection with nothing due (tcp_timer_due_locked) is only looked at.
 */
void
tcp_timer_run(
	void)
{
	struct tcp_endpoint *endpoint;
	struct tcp_endpoint *stack_snapshot[TCP_TIMER_STACK_SNAPSHOT];
	struct tcp_endpoint **snapshot;
	struct tcp_endpoint **allocated;
	unsigned due_count;
	unsigned capacity;
	unsigned count;
	unsigned index;
	int referenced;
	int due;
	unsigned long irq;
	unsigned long socket_irq;
	uint64_t now;
	struct socket *socket;
	struct tcp_discard discard;
	struct tcp_pending *oldest;
	uint8_t *payload;
	uint8_t flags;
	uint32_t sequence;
	uint32_t skip;
	unsigned rewind;
	size_t length;
	uint64_t delay;
	enum tcp_refusal refusal;
	unsigned sent;
	unsigned serial;
	unsigned exponent;
	unsigned immediate;
	uint64_t rto;
	int retries;
	int still_oldest;
	int given_up;
	int error;
	int failed;
	int probe;
	int rack;
	int persist;
	int reset_peer;
	int before;
	int repeated;
	int expired;
	int release;
	int frto;
	uint32_t sent_end;
	uint32_t reset_sequence;
	size_t taken;

	count = 0;
	due_count = 0;
	payload = tcp_timer_payload;
	now = sched_ticks();

	/* A request made from here on asks for the next pass. */
	atomic_store_release(&tcp_pass_wanted, 0U);

	/* The acknowledgements delayed since the last pass go first. */
	tcp_ack_flush();

	/* Closed connections whose devices gave every byte back are freed. */
	tcp_tsq_reap();

	/* Counts the sockets with something due, which sizes the snapshot. */
	irq = spin_lock_irqsave(&tcp_registry_lock);

	for (endpoint = tcp_sockets; endpoint != NULL; endpoint = endpoint->next) {
		if (tcp_timer_idle(endpoint))
			continue;

		socket_irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

		due = tcp_timer_due_locked(endpoint, now);

		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);

		if (due)
			due_count++;
	}

	spin_unlock_irqrestore(&tcp_registry_lock, irq);

	/* Most passes have nothing due. */
	if (due_count == 0)
		return;

	/*
	 * Uses the stack snapshot, or an allocated one when there are more
	 * due than it holds.  Without memory the stack snapshot serves
	 * the first sockets now and the others on a later pass.
	 */
	snapshot = stack_snapshot;
	capacity = TCP_TIMER_STACK_SNAPSHOT;
	allocated = NULL;
	if (due_count > TCP_TIMER_STACK_SNAPSHOT)
		allocated = kern_calloc(due_count, sizeof(*allocated));

	/* Switches to the allocated snapshot when there is one. */
	if (allocated != NULL) {
		snapshot = allocated;
		capacity = due_count;
	}

	/*
	 * Snapshots the referenced sockets so no registry lock is held during
	 * I/O.  One past the count, due only since, waits for the next pass.
	 */
	irq = spin_lock_irqsave(&tcp_registry_lock);

	for (endpoint = tcp_sockets; endpoint != NULL; endpoint = endpoint->next) {
		/* Leaves a socket past the snapshot for the next pass. */
		if (count >= capacity)
			break;

		/* Skips a socket with no timer or retry armed. */
		if (tcp_timer_idle(endpoint))
			continue;

		/* Skips a socket with nothing due. */
		socket_irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

		due = tcp_timer_due_locked(endpoint, now);

		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);

		if (!due)
			continue;

		/* Skips a socket whose closing has begun. */
		referenced = socket_tryref(&endpoint->tcp.inet.socket);
		if (!referenced)
			continue;

		/* Keeps the referenced socket in the snapshot. */
		snapshot[count] = endpoint;
		count++;
	}

	spin_unlock_irqrestore(&tcp_registry_lock, irq);

	/* Handles each socket whose retransmission deadline passed. */
	for (index = 0; index < count; index++) {
		tcp_discard_init(&discard);
		endpoint = snapshot[index];
		socket = &endpoint->tcp.inet.socket;

		/*
		 * TIME_WAIT over, or an orphaned connection's wait in FIN_WAIT_2,
		 * closes the connection; an orphaned one that has closed, by
		 * this or anything else, drops its own reference.
		 */
		irq = spin_lock_irqsave(&socket->lock);

		expired = tcp_close_deadline_expire_locked(endpoint, now);
		release = tcp_orphan_settle_locked(endpoint);

		spin_unlock_irqrestore(&socket->lock, irq);

		/* Drops the orphaned connection's own reference once it has closed. */
		if (release)
			socket_release(socket);

		/* A connection the deadline closed has nothing more for the timer. */
		if (expired) {
			socket_release(socket);
			continue;
		}

		/* Sends the segments and acknowledgements refused before, when their retry is due. */
		tcp_output_retry(endpoint, payload, now);

		/*
		 * A connection whose data has not moved for its TCP_MAXUNACKTIME
		 * is dropped with a reset, whatever its timers.
		 */
		irq = spin_lock_irqsave(&socket->lock);
		reset_peer = tcp_maxunack_expired_locked(endpoint, now);

		/*
		 * RACK's reordering timer that is due finds the segments now
		 * lost (RFC 8985 section 6.3), and a recovery resends them.
		 */
		rack = 0;
		if (!reset_peer)
			rack = tcp_rack_timer_locked(endpoint, now);

		/* Resends the segments the loss detection marked, then wakes a writer for the room they left. */
		if (rack) {
			spin_unlock_irqrestore(&socket->lock, irq);
			tcp_sack_resend(endpoint);
			tcp_recovery_writer_wake(endpoint);
			irq = spin_lock_irqsave(&socket->lock);
		}

		/*
		 * A tail loss probe that is due goes before the timeout (RFC 8985
		 * section 7.3): the last segment sent goes again.  One the device
		 * or the pool refused did not go: it is tried again soon, as a
		 * refused resend of the timeout is, so that the loss it was to
		 * find does not wait for the timeout.
		 */
		probe = 0;
		if (!reset_peer)
			probe = tcp_tlp_take_locked(endpoint, now, payload, &sequence, &flags, &length);
		if (probe) {
			spin_unlock_irqrestore(&socket->lock, irq);

			/* Sends the probe with the socket lock released. */
			error = tcp_send_segment_cut(endpoint, sequence, flags, payload, length, 0, &taken);

			/* A probe is one segment; one a smaller size cut went in part, and its rest is lost as on the wire. */
			if (error != 0 && taken != 0)
				error = 0;
			refusal = tcp_refusal_of(error);

			irq = spin_lock_irqsave(&socket->lock);
			if (error == 0) {
				endpoint->tcp.counters.retransmit_segments++;
				endpoint->tcp.counters.retransmit_bytes += length;
				endpoint->tcp.counters.tlp_probes++;
				endpoint->tcp.counters.tlp_bytes += length;
				endpoint->tcp.tlp_refused = 0;
			} else {
				endpoint->tcp.tlp_out = 0;

				/* A refusal that passes by waiting leaves the probe to be sent again. */
				if (tcp_refusal_retries(refusal))
					tcp_tlp_retry_locked(endpoint, refusal, now);
			}

			spin_unlock_irqrestore(&socket->lock, irq);
			socket_release(socket);
			continue;
		}

		/*
		 * Only a segment handed to the device has a retransmission
		 * deadline; the unsent ones wait for the output retry.
		 */
		sent = tcp_sent_count_locked(endpoint);
		if (!reset_peer &&
		    (sent == 0 ||
		     endpoint->tcp.retransmit_deadline > now)) {
			/*
			 * With nothing to retransmit, an armed idle probe is
			 * the other reason this socket may need attention.
			 */
			probe = 0;
			if (endpoint->tcp.send_count == 0 &&
			    endpoint->tcp.keepalive_deadline != 0 &&
			    endpoint->tcp.keepalive_deadline <= now)
				probe = tcp_keepalive_expire_locked(endpoint, now);
			spin_unlock_irqrestore(&socket->lock, irq);

			/* A peer that answered no probe at all is gone. */
			if (probe < 0) {
				tcp_forget_peer(endpoint);
				socket_set_error(socket, ETIMEDOUT);
				socket_wake_connect(socket);
				socket_wake_receive(socket);
				socket_release(socket);
				continue;
			}

			/*
			 * The probe is an acknowledgement for the last byte
			 * already sent, which the peer answers without
			 * delivering anything to its reader.
			 */
			if (probe > 0)
				(void)tcp_send_segment_at(endpoint,
				    endpoint->tcp.send_next - 1U, TCP_ACK,
				    NULL, 0);
			socket_release(socket);
			continue;
		}

		/*
		 * A window too small for the oldest segment is probed by the
		 * persist timer, apart from the retransmission backoff, and
		 * given up only by its own rules; otherwise a
		 * segment resent for R2 without an answer from the peer abandons
		 * the attempt (RFC 1122 section 4.2.3.5).  Entering or leaving
		 * the persist state starts its backoff over.
		 */
		persist = 0;
		given_up = 0;
		if (!reset_peer)
			persist = tcp_persist_applies_locked(endpoint);
		if (reset_peer) {
			given_up = 1;
		} else if (persist) {
			if (endpoint->tcp.persist == 0) {
				endpoint->tcp.persist = 1;
				endpoint->tcp.persist_shift = 0;
			}

			/* The persist timer's own rules (FreeBSD's). */
			given_up = tcp_persist_given_up_locked(endpoint, now);
		} else {
			tcp_persist_leave_locked(endpoint);
			given_up = tcp_retransmit_given_up_locked(endpoint, now);
		}

		/*
		 * A connection dropped for TCP_MAXUNACKTIME tells its peer with a
		 * reset, before it forgets the peer.  Its sequence number is
		 * SND.UNA, which a peer that has acknowledged all it took expects
		 * (RFC 5961 section 3.2 takes a reset only there); a peer that
		 * challenges it is answered by the reset of a connection gone.
		 */
		if (reset_peer) {
			reset_sequence = endpoint->tcp.send_unacknowledged;
			spin_unlock_irqrestore(&socket->lock, irq);
			(void)tcp_send_segment_at(endpoint, reset_sequence, TCP_RST | TCP_ACK, NULL, 0);
			irq = spin_lock_irqsave(&socket->lock);
		}

		/* A connection given up or dropped is closed, and those waiting on it hear why. */
		if (given_up) {
			tcp_retransmit_reset(endpoint, &discard);
			endpoint->tcp.state = TCP_CLOSED;
			endpoint->tcp.active_connect_generation = 0;
			endpoint->tcp.connect_wait_deadline = 0;
			tcp_forget_peer(endpoint);
			spin_unlock_irqrestore(&socket->lock, irq);
			tcp_discard_free(&discard);
			tcp_orphan_release(endpoint);
			socket_set_error(socket, ETIMEDOUT);
			if (endpoint->tcp.listener != NULL) {
				tcp_listener_remove(endpoint);
				/* Queue ownership. */
				socket_release(socket);
				/* Timer snapshot ownership. */
				socket_release(socket);
				continue;
			}

			socket_wake_connect(socket);
			socket_wake_receive(socket);
			socket_release(socket);
			continue;
		}

		/*
		 * The oldest outstanding segment is the one a timeout
		 * resends; anything after it follows once the peer
		 * acknowledges this one.  It is copied out so the send can
		 * happen with the lock released.
		 */
		oldest = &endpoint->tcp.send_queue[endpoint->tcp.send_first];
		sequence = oldest->sequence;
		flags = oldest->flags;
		length = oldest->length;

		/*
		 * A SYN with Fast Open's data goes again without it, and without
		 * the option (RFC 7413 section 4.2.2): the data follows the
		 * handshake, which acknowledges the SYN alone.
		 */
		if ((flags & TCP_SYN) != 0)
			length = 0;

		/* Drops the connection when the data does not fit the timer's buffer. */
		if (length > sizeof(tcp_timer_payload)) {
			tcp_retransmit_reset(endpoint, &discard);
			endpoint->tcp.state = TCP_CLOSED;
			endpoint->tcp.active_connect_generation = 0;
			endpoint->tcp.connect_wait_deadline = 0;
			tcp_forget_peer(endpoint);
			spin_unlock_irqrestore(&socket->lock, irq);
			tcp_discard_free(&discard);
			tcp_orphan_release(endpoint);
			socket_set_error(socket, EIO);
			socket_release(socket);
			continue;
		}

		/*
		 * Its payload from what the peer has not acknowledged: a part
		 * of it may be, when it went cut (tcp_send_segment_cut).
		 */
		skip = 0;
		before = tcp_sequence_before(sequence, endpoint->tcp.send_unacknowledged);
		if (length != 0 && before) {
			skip = endpoint->tcp.send_unacknowledged - sequence;
			if (skip >= length)
				skip = 0;
		}
		if (length != 0)
			kern_memcpy(payload, oldest->packet->storage + oldest->payload_offset + skip, length - skip);

		/*
		 * Counts the resend of the oldest segment, and backs the timeout
		 * off exponentially, up to the longest, when it really expired:
		 * an immediate resend (recovery, a reopened window) does not
		 * double it.
		 */
		endpoint->tcp.retransmit_count++;
		endpoint->tcp.retransmit_serial++;
		serial = endpoint->tcp.retransmit_serial;
		immediate = endpoint->tcp.retransmit_immediate;
		endpoint->tcp.retransmit_immediate = 0;
		if (!immediate && !persist)
			endpoint->tcp.rto_backoff++;
		exponent = endpoint->tcp.rto_backoff;

		/*
		 * A timeout that really expired starts a recovery up to the most
		 * ever sent (RFC 6582 section 4, BSD's snd_max), whose duplicates start no
		 * fast retransmit, and goes back to the oldest segment (RFC 5681
		 * section 3.1, as BSD sets snd_nxt back to snd_una): the timer
		 * resends it, every segment sent after it is unsent again, and
		 * they go again in order as the congestion window, one segment
		 * now, grows in slow start with each acknowledgement.  A burst
		 * that lost a whole flight then costs one timeout and a few
		 * round trips, not a round trip for each segment.  The resends
		 * are not timed (Karn); the first new segment's sample ends the
		 * backoff.  Not while a thread is sending the unsent entries: the
		 * segments after the oldest then wait for their partial
		 * acknowledgements as before.
		 */
		if (!immediate && !persist) {
			/* The count of resends is of one oldest segment: an acknowledgement that moved SND.UNA starts it over. */
			if (endpoint->tcp.blackhole_sequence != endpoint->tcp.send_unacknowledged) {
				endpoint->tcp.blackhole_sequence = endpoint->tcp.send_unacknowledged;
				endpoint->tcp.blackhole_resends = 0;
			}

			/* A full-sized segment lost twice in a row may be one a path drops unseen. */
			tcp_blackhole_check_locked(endpoint, length - skip);

			/*
			 * The SACK marks go (RFC 6675 section 5.1): after a
			 * timeout what the peer holds is learnt again.
			 */
			tcp_sack_clear_locked(endpoint, 1);

			/* A probe's outcome no longer matters: the timeout has taken the loss. */
			endpoint->tcp.loss_deadline = 0;
			endpoint->tcp.loss_timer = TCP_LOSS_TIMER_NONE;
			endpoint->tcp.tlp_out = 0;

			/* Repeated within the recovery an earlier timeout started (or F-RTO's checking), or the first. */
			repeated = 0;
			if (endpoint->tcp.recovery_by_timeout != 0 || endpoint->tcp.frto_state != 0)
				repeated = 1;

			/*
			 * A first timeout of a connection that has more in flight is
			 * checked by F-RTO (RFC 5682): the window and threshold are
			 * kept to be restored if it proves spurious.
			 */
			sent = tcp_sent_count_locked(endpoint);
			frto = 0;
			if (tcp_frto_enabled != 0 &&
			    !repeated &&
			    sent > 1U &&
			    endpoint->tcp.send_flushing == 0 &&
			    (endpoint->tcp.state == TCP_ESTABLISHED || endpoint->tcp.state == TCP_CLOSE_WAIT))
				frto = 1;
			endpoint->tcp.prr_on = 0;
			endpoint->tcp.undo_on = 0;
			endpoint->tcp.ecn_no_undo = 0;
			endpoint->tcp.frto_state = 0;
			endpoint->tcp.frto_allow = 0;
			endpoint->tcp.eifel_state = TCP_EIFEL_NONE;
			if (frto) {
				endpoint->tcp.undo_cwnd = endpoint->tcp.cwnd;
				endpoint->tcp.undo_ssthresh = endpoint->tcp.ssthresh;
			}
			tcp_cwnd_loss_locked(endpoint, 1, repeated);
			endpoint->tcp.recover = endpoint->tcp.send_max;
			sent_end = tcp_sent_end_locked(endpoint);
			before = tcp_sequence_before(endpoint->tcp.recover, sent_end);
			if (before)
				endpoint->tcp.recover = sent_end;
			endpoint->tcp.recovery = 1;
			endpoint->tcp.recovery_by_timeout = 0;
			endpoint->tcp.duplicate_acks = 0;
			endpoint->tcp.dupack_guard = 0;
			sent = tcp_sent_count_locked(endpoint);
			if (frto) {
				/*
				 * F-RTO: only the oldest goes again for now; the first
				 * acknowledgements decide, or with timestamps the first
				 * one's echo (RFC 3522).
				 */
				endpoint->tcp.recovery = 0;
				endpoint->tcp.frto_state = 1;
				endpoint->tcp.frto_recover = endpoint->tcp.recover;
				endpoint->tcp.frto_resent_end = sequence + oldest->advance;
				if (endpoint->tcp.ts_on != 0) {
					endpoint->tcp.eifel_state = TCP_EIFEL_ARMED;
					tcp_eifel_resend_locked(endpoint, endpoint->tcp.frto_resent_end);
				}
			} else if (endpoint->tcp.send_flushing == 0) {
				endpoint->tcp.recovery_by_timeout = 1;
				for (rewind = 1; rewind < sent; rewind++)
					endpoint->tcp.send_queue[tcp_send_slot(endpoint, rewind)].rewound = 1;

				/* Leaves everything but the oldest entry for the sender. */
				endpoint->tcp.send_unsent = endpoint->tcp.send_count - 1U;
			} else {
				endpoint->tcp.recovery_by_timeout = 2;
			}

			/* The window's use is measured afresh from the one segment it now lets go. */
			tcp_cwnd_usage_reset_locked(endpoint);
		}

		/*
		 * The next deadline: the timeout doubled as many times as it is
		 * backed off, or in the persist state the next probe's interval,
		 * whose step then moves on (up to the last).
		 */
		rto = tcp_rto_locked(endpoint);
		delay = tcp_backoff_timeout(rto, exponent);
		if (persist) {
			delay = tcp_persist_interval_locked(endpoint);
			if (endpoint->tcp.persist_shift < TCP_PERSIST_SHIFT_MAX)
				endpoint->tcp.persist_shift++;
		}

		/* The deadline itself. */
		endpoint->tcp.retransmit_deadline = now + delay;

		/*
		 * Karn's rule (RFC 6298 section 3): an acknowledgement of a
		 * segment resent may answer either sending, so the segment gives
		 * no round-trip sample from now on.  It is the latest sending of
		 * it, for the loss detection.
		 */
		oldest->retransmitted = 1;
		oldest->owed_offset = 0;
		oldest->sent_us = tcp_now_us();
		oldest->tx_order = ++endpoint->tcp.send_order;
		tcp_rate_sent_locked(endpoint, oldest);

		/*
		 * A SYN (or SYN-ACK) resent, which goes without ECN: a server
		 * that sent one marks none of its data (RFC 9768 section 3.1.5).
		 */
		if (endpoint->tcp.state == TCP_SYN_SENT || endpoint->tcp.state == TCP_SYN_RECEIVED)
			endpoint->tcp.syn_timed_out = 1;

		/* A resent SYN-ACK goes without ECN. */
		if (endpoint->tcp.state == TCP_SYN_RECEIVED)
			endpoint->tcp.ecn_ect = 0;

		/*
		 * A resend into a window that cannot take it probes the window
		 * (RFC 9293 section 3.8.6.1): it is sent again at
		 * once when the window opens, rather than at the backed-off
		 * timeout.
		 */
		oldest->probe = 0;
		if (length != 0 &&
		    sequence + oldest->advance - endpoint->tcp.send_unacknowledged > (uint32_t)endpoint->tcp.peer_window)
			oldest->probe = 1;

		/* Sent again for a loss within this recovery: the SACK resends pass it by, and the Eifel detection notes it. */
		if (immediate == TCP_IMMEDIATE_LOSS) {
			oldest->resent = 1;
			oldest->resend_order = endpoint->tcp.resend_serial++;
			tcp_eifel_resend_locked(endpoint, sequence + oldest->advance);
		}

		spin_unlock_irqrestore(&socket->lock, irq);

		/* Resends the oldest segment, cut to the segment size. */
		error = tcp_send_segment_cut(endpoint, sequence + skip, flags, payload, length - skip, TCP_OUTPUT_RETRIED, &taken);
		refusal = tcp_refusal_of(error);

		/*
		 * A resend the device took is counted for net.tcpstats.  One the
		 * device or the pool refused did not happen: the backoff is taken
		 * back and the resend tried again soon, rather than
		 * after the doubled timeout; soon is TCP_SEND_RETRY_MS once it has
		 * been refused before, so a device that never
		 * completes is not tried every tick.  One lost for an unresolved
		 * neighbour keeps the backoff, as one lost on the wire.
		 */
		irq = spin_lock_irqsave(&socket->lock);

		/*
		 * The first piece went and a later one was refused: the resend
		 * happened, and the rest of the segment is owed to the output
		 * retry rather than lost.  A later piece lost or failed is as
		 * lost on the wire.
		 */
		if (error != 0 && taken != 0) {
			if (tcp_refusal_retries(refusal))
				tcp_owe_tail_locked(endpoint, sequence + skip + (uint32_t)taken, refusal, now);
			error = 0;
			refusal = TCP_REFUSAL_NONE;
		}

		/* A timer resend the device took counts for the black hole fallback, for the oldest it was of. */
		if (!immediate && !persist && error == 0 &&
		    endpoint->tcp.blackhole_sequence == sequence + skip &&
		    endpoint->tcp.blackhole_resends < 255U)
			endpoint->tcp.blackhole_resends++;

		if (error == 0) {
			endpoint->tcp.counters.retransmit_segments++;
			endpoint->tcp.counters.retransmit_bytes += length - skip;
			if (immediate == TCP_IMMEDIATE_LOSS)
				tcp_recovery_resent_locked(endpoint, (uint32_t)(length - skip));
		}

		/* A refused resend of the segment still oldest, whose backoff no one has moved since. */
		sent = tcp_sent_count_locked(endpoint);
		retries = tcp_refusal_retries(refusal);
		still_oldest = 0;
		if (retries &&
		    sent != 0 &&
		    endpoint->tcp.send_queue[endpoint->tcp.send_first].sequence == sequence &&
		    endpoint->tcp.retransmit_serial == serial)
			still_oldest = 1;
		if (still_oldest) {
			delay = tcp_refusal_delay(refusal);
			if (endpoint->tcp.retransmit_refused != 0)
				delay = tcp_refusal_delay(TCP_REFUSAL_WAIT);
			if (endpoint->tcp.retransmit_count != 0)
				endpoint->tcp.retransmit_count--;
			endpoint->tcp.retransmit_deadline = now + delay;

			/* The doubling taken back too, unless a sample has set it again meanwhile; an immediate one stays so. */
			if (!immediate && !persist && endpoint->tcp.rto_backoff == exponent)
				endpoint->tcp.rto_backoff--;
			if (persist && endpoint->tcp.persist_shift != 0)
				endpoint->tcp.persist_shift--;
			endpoint->tcp.retransmit_immediate = immediate;

			/* The next refused resend knows this one was refused too. */
			endpoint->tcp.retransmit_refused = 1;
		}

		/* A resend that went, or was lost as on the wire, ends the run of refusals. */
		if (!retries)
			endpoint->tcp.retransmit_refused = 0;

		spin_unlock_irqrestore(&socket->lock, irq);

		/* A hard send error abandons the attempt the segment belonged to. */
		if (refusal == TCP_REFUSAL_HARD) {
			failed = 0;
			irq = spin_lock_irqsave(&socket->lock);
			sent = tcp_sent_count_locked(endpoint);
			if (sent != 0 &&
			    endpoint->tcp.send_queue[endpoint->tcp.send_first]
				.sequence == sequence) {
				tcp_retransmit_reset(endpoint, &discard);
				endpoint->tcp.state = TCP_CLOSED;
				endpoint->tcp.active_connect_generation = 0;
				endpoint->tcp.connect_wait_deadline = 0;
				tcp_forget_peer(endpoint);
				failed = 1;
			}

			spin_unlock_irqrestore(&socket->lock, irq);
			tcp_discard_free(&discard);
			if (!failed) {
				socket_release(socket);
				continue;
			}

			tcp_orphan_release(endpoint);
			socket_set_error(socket, error);
			if (endpoint->tcp.listener != NULL) {
				tcp_listener_remove(endpoint);
				/* Queue ownership. */
				socket_release(socket);
				/* Timer snapshot ownership. */
				socket_release(socket);
				continue;
			}

			socket_wake_connect(socket);
			socket_release(socket);
			continue;
		}

		socket_release(socket);
	}

	/* Frees the allocated snapshot; the references were all released above. */
	if (allocated != NULL)
		kern_free(allocated);
}

/*
 * Reports the earliest retransmission deadline, or zero without one.
 *
 * A socket's deadline is its oldest sent segment's retransmission, or with
 * nothing queued its idle probe, and its output retry when that comes
 * first: unsent segments and pending acknowledgements have no
 * retransmission deadline of their own.
 */
uint64_t
tcp_timer_next_deadline(
	void)
{
	struct tcp_endpoint *endpoint;
	uint64_t deadline;
	unsigned long irq;
	uint64_t candidate;
	uint64_t retry;
	uint64_t unacked;
	uint64_t closing;
	uint64_t probe;
	unsigned long socket_irq;
	unsigned sent;

	deadline = 0;
	irq = spin_lock_irqsave(&tcp_registry_lock);

	/* Takes the minimum over every socket with a segment outstanding. */
	for (endpoint = tcp_sockets; endpoint != NULL; endpoint = endpoint->next) {
		if (tcp_timer_idle(endpoint))
			continue;

		socket_irq = spin_lock_irqsave(
		    &endpoint->tcp.inet.socket.lock);

		/* The oldest sent segment's retransmission, or with nothing queued the idle probe. */
		sent = tcp_sent_count_locked(endpoint);
		candidate = 0;
		if (sent != 0)
			candidate = endpoint->tcp.retransmit_deadline;
		else if (endpoint->tcp.send_count == 0)
			candidate = endpoint->tcp.keepalive_deadline;

		/* The tail loss probe, when it comes before the timeout. */
		probe = 0;
		if (sent != 0)
			probe = endpoint->tcp.loss_deadline;

		/* Takes the probe when it comes first. */
		if (probe != 0 && (candidate == 0 || probe < candidate))
			candidate = probe;

		/*
		 * The output retry's deadline, unless a thread is sending the
		 * unsent entries: the retry is not due then, and a deadline
		 * already passed would keep the worker from sleeping until that
		 * thread is done.  It wakes the worker when it is.
		 */
		retry = 0;
		if (endpoint->tcp.send_flushing == 0)
			retry = endpoint->tcp.output_retry_deadline;

		/* The TCP_MAXUNACKTIME limit, when it comes first. */
		unacked = 0;
		if (endpoint->tcp.maxunack != 0 && endpoint->tcp.unack_since != 0)
			unacked = endpoint->tcp.unack_since + endpoint->tcp.maxunack;
		if (unacked != 0 && (candidate == 0 || unacked < candidate))
			candidate = unacked;

		/* The end of TIME_WAIT, or of an orphaned connection's wait in FIN_WAIT_2, when it comes first. */
		closing = endpoint->close_deadline;
		if (closing != 0 && (candidate == 0 || closing < candidate))
			candidate = closing;

		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);

		/* The output retry, when it is due before the socket's other deadline. */
		if (retry != 0 && (candidate == 0 || retry < candidate))
			candidate = retry;

		/* The earliest so far. */
		if (candidate != 0 && (deadline == 0 || candidate < deadline))
			deadline = candidate;
	}

	spin_unlock_irqrestore(&tcp_registry_lock, irq);

	/* Reports the earliest deadline. */
	return deadline;
}

/*
 * Copies net.tcpstats: the header and each registered TCP socket.
 *
 * The registry lock is held across the count and the copy, so the entries
 * written are the ones counted; each socket is read under its own lock,
 * taken after the registry's as the timer takes them.  Without an output,
 * or with one shorter than needed (ENOMEM), only the length is reported.
 * A reader that is not the superuser is given every socket without its
 * sequence numbers.
 */
int
tcp_stats_copy(
	void *output,
	size_t capacity,
	size_t *needed,
	int superuser)
{
	struct tcp_stats_header header;
	struct tcp_stats_entry entry;
	struct packet_buf_pool_usage usage;
	struct tcp_endpoint *endpoint;
	uint8_t *place;
	unsigned long irq;
	unsigned long socket_irq;
	uint32_t count;
	uint64_t now;
	int error;

	/* The moment of the reading and the packet pool's use at it. */
	now = sched_ticks();
	packet_buf_pool_usage(&usage);

	/* The sockets, counted and copied with the registry held still. */
	irq = spin_lock_irqsave(&tcp_registry_lock);

	/* Counts them, which sizes the value. */
	count = 0;
	for (endpoint = tcp_sockets; endpoint != NULL; endpoint = endpoint->next)
		count++;

	/* The length, and nothing written without a buffer or with one too small. */
	*needed = sizeof(header) + (size_t)count * sizeof(entry);
	error = 0;
	if (output != NULL && capacity < *needed)
		error = ENOMEM;
	if (output == NULL || error != 0) {
		spin_unlock_irqrestore(&tcp_registry_lock, irq);
		return error;
	}

	/* The header. */
	kern_memset(&header, 0, sizeof(header));
	header.version = TCP_STATS_VERSION;
	header.struct_size = sizeof(header);
	header.element_size = sizeof(entry);
	header.count = count;
	header.packets_total = usage.total;
	header.packets_used = usage.used;
	header.packets_used_max = usage.used_max;
	header.packet_alloc_failures = usage.alloc_failures;
	header.time_ms = kern_ticks_to_ms(now);
	header.jumbo_total = usage.jumbo_total;
	header.jumbo_used = usage.jumbo_used;
	header.jumbo_used_max = usage.jumbo_used_max;
	header.jumbo_reserve = usage.jumbo_reserve;
	header.jumbo_alloc_failures = usage.jumbo_alloc_failures;
	place = output;
	kern_memcpy(place, &header, sizeof(header));
	place += sizeof(header);

	/* Each socket after it, as one moment of its own state. */
	for (endpoint = tcp_sockets; endpoint != NULL; endpoint = endpoint->next) {
		socket_irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);
		tcp_stats_fill_locked(endpoint, now, superuser, &entry);
		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);

		kern_memcpy(place, &entry, sizeof(entry));
		place += sizeof(entry);
	}

	spin_unlock_irqrestore(&tcp_registry_lock, irq);

	/* Succeeded: the header and every socket are in the output. */
	return 0;
}

/*
 * Gives the name of a congestion control (TCP_CC_*), as TCP_CONGESTION and
 * net.tcp.congestion show it.
 */
const char *
tcp_cc_name(
	unsigned cc)
{
	/* A number this kernel does not have is shown as the first. */
	if (cc >= TCP_CC_COUNT)
		return tcp_cc_names[TCP_CC_RENO];

	/* Succeeded: its name. */
	return tcp_cc_names[cc];
}

/*
 * Finds the congestion control a name of length bytes names, as FreeBSD
 * reads TCP_CONGESTION: up to the first NUL, no more than TCP_CA_NAME_MAX
 * - 1 bytes of it (a longer one is cut there).  An empty name fails with
 * EINVAL, one this kernel does not have with ESRCH.
 */
int
tcp_cc_lookup(
	const char *name,
	size_t length,
	unsigned *cc)
{
	const char *known;
	size_t used;
	size_t index;
	unsigned candidate;
	int same;
	int error;

	/* Counts the bytes before a NUL, within the longest name. */
	used = 0;
	while (used < length &&
	       used < TCP_CA_NAME_MAX - 1U &&
	       name[used] != '\0')
		used++;

	/* An empty name names nothing. */
	if (used == 0)
		return EINVAL;

	/* Looks for the congestion control whose name is the same bytes and no more. */
	error = ESRCH;
	for (candidate = 0;
	     candidate < TCP_CC_COUNT;
	     candidate++) {
		known = tcp_cc_names[candidate];

		/* Compares the bytes given with this name's. */
		same = 1;
		for (index = 0; index < used; index++) {
			/* A byte that differs makes it another name. */
			if (known[index] != name[index]) {
				same = 0;
				break;
			}
		}

		/* The whole name matches only when this one ends where the given one does. */
		if (same && known[used] == '\0') {
			*cc = candidate;
			error = 0;
			break;
		}
	}

	/* Reports that no congestion control has the name. */
	if (error != 0)
		return error;

	/* Succeeded: the congestion control is found. */
	return 0;
}

/* Gives the congestion control a new socket starts with (TCP_CC_*). */
unsigned
tcp_cc_default(
	void)
{
	unsigned cc;

	/* The word net.tcp.congestion last set. */
	cc = __atomic_load_n(&tcp_cc_default_value, __ATOMIC_RELAXED);
	return cc;
}

/* Sets the congestion control a new socket starts with (TCP_CC_*, one tcp_cc_lookup found). */
void
tcp_cc_set_default(
	unsigned cc)
{
	/* Only a number this kernel has. */
	if (cc >= TCP_CC_COUNT)
		return;

	/* The word new sockets read. */
	__atomic_store_n(&tcp_cc_default_value, cc, __ATOMIC_RELAXED);
}

/*
 * Arms or disarms the idle probe for one socket.
 *
 * The caller holds the socket lock.  Only an established connection probes:
 * there is nothing to keep alive before it exists or after it is gone.
 */
static void
tcp_keepalive_arm_locked(
	struct tcp_endpoint *endpoint,
	uint64_t now)
{
	endpoint->tcp.keepalive_probes = 0;

	/* Disarms when the option is off or the connection is not up. */
	if (endpoint->tcp.inet.socket.keepalive == 0 ||
	    endpoint->tcp.state != TCP_ESTABLISHED) {
		endpoint->tcp.keepalive_deadline = 0;
		return;
	}

	/* Restarts the idle period. */
	endpoint->tcp.keepalive_deadline = now + endpoint->tcp.keepalive_idle;
}

/*
 * Reacts to SO_KEEPALIVE being set or cleared on an existing socket.
 */
static void
tcp_keepalive_changed(
	struct socket *socket)
{
	struct tcp_endpoint *endpoint;
	unsigned long irq;
	uint64_t now;

	endpoint = tcp_endpoint(socket);

	/* Handles a socket that is not a TCP endpoint. */
	if (endpoint == NULL)
		return;

	/* Arms or disarms the idle probe under the socket lock. */
	now = sched_ticks();
	irq = spin_lock_irqsave(&socket->lock);
	tcp_keepalive_arm_locked(endpoint, now);
	spin_unlock_irqrestore(&socket->lock, irq);

	/* The worker learns of a deadline the option armed or disarmed. */
	net_worker_wakeup();
}

/*
 * Sets one of the idle probing options of a connection.
 *
 * TCP_KEEPIDLE and TCP_KEEPINTVL take seconds, TCP_KEEPCNT a number of
 * probes, each from 1 to TCP_KEEP_MAX (EINVAL outside).  A new idle time
 * restarts the idle period of a connection that probes; a new interval or
 * count is used from the next probe on.
 */
static int
tcp_keepalive_set(
	struct tcp_endpoint *endpoint,
	int option,
	int requested)
{
	unsigned milliseconds;
	unsigned long irq;
	uint64_t now;

	/* A value of at least 1 and no more than the most taken. */
	if (requested < 1 || requested > TCP_KEEP_MAX)
		return EINVAL;
	milliseconds = (unsigned)requested * 1000U;

	/* Has the connection probe by it. */
	now = sched_ticks();
	irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

	if (option == TCP_KEEPIDLE) {
		endpoint->tcp.keepalive_idle_ms = milliseconds;
		endpoint->tcp.keepalive_idle = kern_ms_to_ticks((uint64_t)milliseconds);
		tcp_keepalive_arm_locked(endpoint, now);
	} else if (option == TCP_KEEPINTVL) {
		endpoint->tcp.keepalive_interval_ms = milliseconds;
		endpoint->tcp.keepalive_interval = kern_ms_to_ticks((uint64_t)milliseconds);
	} else {
		endpoint->tcp.keepalive_count = (unsigned)requested;
	}

	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);

	/* The worker learns of a deadline the new idle time moved. */
	net_worker_wakeup();

	/* Succeeded: the connection probes by the new value. */
	return 0;
}

/*
 * Reports one of the idle probing options of a connection: the seconds of
 * TCP_KEEPIDLE or TCP_KEEPINTVL (rounded down), or the count of TCP_KEEPCNT.
 */
static int
tcp_keepalive_get(
	struct tcp_endpoint *endpoint,
	int option)
{
	unsigned long irq;
	unsigned current;

	/* Samples the value under the lock that guards its changes. */
	irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

	if (option == TCP_KEEPIDLE)
		current = endpoint->tcp.keepalive_idle_ms / 1000U;
	else if (option == TCP_KEEPINTVL)
		current = endpoint->tcp.keepalive_interval_ms / 1000U;
	else
		current = endpoint->tcp.keepalive_count;

	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);

	/* Reports the value. */
	return (int)current;
}

/*
 * Sets one option at the TCP protocol level.
 */
static int
tcp_setsockopt(
	struct socket *socket,
	int level,
	int option,
	const void *value,
	socklen_t length)
{
	struct tcp_endpoint *endpoint;
	unsigned long irq;
	unsigned cc;
	uint32_t mss;
	int enabled;
	int error;
	int wake;

	/* IPv6's options (IPV6_V6ONLY, IPV6_TCLASS) are the internet socket layer's. */
	if (socket != NULL && level == IPPROTO_IPV6) {
		endpoint = tcp_endpoint(socket);
		error = inet_socket_setsockopt(&endpoint->tcp.inet, level, option, value, length);
		if (error != 0)
			return error;
		return 0;
	}

	/* IPv4's (IP_TOS) are too; one it does not know is no option of this socket's. */
	if (socket != NULL && level == IPPROTO_IP) {
		endpoint = tcp_endpoint(socket);
		error = inet_socket_setsockopt(&endpoint->tcp.inet, level, option, value, length);
		if (error == EOPNOTSUPP)
			return ENOPROTOOPT;
		if (error != 0)
			return error;
		return 0;
	}

	/* Only this protocol's own level is handled here. */
	if (socket == NULL || level != IPPROTO_TCP)
		return ENOPROTOOPT;

	/* The idle probing of the connection. */
	if (option == TCP_KEEPIDLE ||
	    option == TCP_KEEPINTVL ||
	    option == TCP_KEEPCNT) {
		if (value == NULL || length != sizeof(enabled))
			return EINVAL;
		kern_memcpy(&enabled, value, sizeof(enabled));
		endpoint = tcp_endpoint(socket);
		error = tcp_keepalive_set(endpoint, option, enabled);
		if (error != 0)
			return error;

		/* Succeeded: the probing follows the new value. */
		return 0;
	}

	/*
	 * TCP_CONGESTION: a name, which takes effect at once in any state;
	 * the window and the threshold stay, the new control's measures start
	 * afresh.
	 */
	if (option == TCP_CONGESTION) {
		/* Only a TCP socket has a congestion control. */
		endpoint = tcp_endpoint(socket);
		if (endpoint == NULL)
			return ENOPROTOOPT;

		/* A name has to be given. */
		if (value == NULL)
			return EINVAL;

		/* Finds the congestion control the name names. */
		error = tcp_cc_lookup(value, length, &cc);
		if (error != 0)
			return error;

		/* Has the connection use it. */
		irq = spin_lock_irqsave(&socket->lock);

		tcp_cc_set_locked(endpoint, cc);
		endpoint->tcp.cc_chosen = 1;

		spin_unlock_irqrestore(&socket->lock, irq);

		/* Succeeded: the connection uses it. */
		return 0;
	}

	/* TCP_FASTOPEN: an int, or a struct tcp_fastopen with a key shared with the server. */
	if (option == TCP_FASTOPEN) {
		endpoint = tcp_endpoint(socket);
		error = tcp_fastopen_set(endpoint, value, length);
		if (error != 0)
			return error;

		/* Succeeded: Fast Open is on or off for the socket. */
		return 0;
	}

	/* TCP_INFO is read only (FreeBSD refuses it the same way). */
	if (option == TCP_INFO)
		return EINVAL;

	/* The other options are an int. */
	if (option != TCP_NODELAY && option != TCP_MAXUNACKTIME && option != TCP_MAXSEG)
		return ENOPROTOOPT;
	if (value == NULL || length != sizeof(enabled))
		return EINVAL;
	kern_memcpy(&enabled, value, sizeof(enabled));

	endpoint = tcp_endpoint(socket);

	/* Handles a socket that is not a TCP endpoint. */
	if (endpoint == NULL)
		return ENOPROTOOPT;

	/*
	 * TCP_MAXSEG: a cap on the segment size, which the SYN's offer and the
	 * size the connection starts with take (tcp_path_mss), and which an
	 * established connection's segments take at once when they are
	 * larger; the entries queued larger are cut as they go
	 * (tcp_send_segment_cut).  It never raises them.
	 */
	if (option == TCP_MAXSEG) {
		if (enabled < (int)TCP_MAXSEG_MIN || enabled > 65535)
			return EINVAL;

		/* Applies the cap to the connection and cuts its segment size to it. */
		irq = spin_lock_irqsave(&socket->lock);

		atomic_store_release(&endpoint->tcp.user_mss, (unsigned)enabled);
		mss = (uint32_t)enabled;
		if (endpoint->tcp.ts_on != 0)
			mss -= TCP_TIMESTAMP_BYTES;

		/* Cuts the segment size already in use to the cap. */
		if (endpoint->tcp.send_mss != 0 && mss < endpoint->tcp.send_mss) {
			endpoint->tcp.send_mss = mss;
			tcp_cwnd_usage_reset_locked(endpoint);
		}

		spin_unlock_irqrestore(&socket->lock, irq);

		/* Succeeded: the cap is in force. */
		return 0;
	}

	/*
	 * TCP_MAXUNACKTIME: the seconds a connection's data may go without
	 * progress before it is dropped with a reset, 0 for never.
	 */
	if (option == TCP_MAXUNACKTIME) {
		if (enabled < 0)
			return EINVAL;
		irq = spin_lock_irqsave(&socket->lock);

		endpoint->tcp.maxunack_seconds = (unsigned)enabled;
		endpoint->tcp.maxunack = kern_ms_to_ticks((uint64_t)(unsigned)enabled * 1000U);

		spin_unlock_irqrestore(&socket->lock, irq);

		/* The worker learns of the new deadline. */
		net_worker_wakeup();
		return 0;
	}

	/*
	 * TCP_NODELAY: set, Nagle's algorithm holds no short segment back, and
	 * one it holds now has the network worker send it.
	 */
	irq = spin_lock_irqsave(&socket->lock);

	endpoint->tcp.nodelay = enabled != 0;
	wake = 0;
	if (endpoint->tcp.nodelay != 0 && endpoint->tcp.send_unsent != 0) {
		endpoint->tcp.output_retry_on_pass = 1;
		if (endpoint->tcp.output_retry_deadline == 0)
			endpoint->tcp.output_retry_deadline = sched_ticks();
		wake = 1;
	}

	spin_unlock_irqrestore(&socket->lock, irq);

	/* The worker learns of the segment it sends. */
	if (wake)
		net_worker_wakeup();

	/* Reports successful completion. */
	return 0;
}

/*
 * Reads one option at the TCP protocol level.
 */
static int
tcp_getsockopt(
	struct socket *socket,
	int level,
	int option,
	void *value,
	socklen_t *length)
{
	struct tcp_endpoint *endpoint;
	struct tcp_info info;
	const char *name;
	unsigned long irq;
	unsigned cc;
	unsigned user_mss;
	size_t name_length;
	size_t copied;
	uint64_t now;
	int enabled;
	int error;

	/* IPv6's options (IPV6_V6ONLY, IPV6_TCLASS) are the internet socket layer's. */
	if (socket != NULL && level == IPPROTO_IPV6) {
		endpoint = tcp_endpoint(socket);
		error = inet_socket_getsockopt(&endpoint->tcp.inet, level, option, value, length);
		if (error != 0)
			return error;
		return 0;
	}

	/* IPv4's (IP_TOS) are too; one it does not know is no option of this socket's. */
	if (socket != NULL && level == IPPROTO_IP) {
		endpoint = tcp_endpoint(socket);
		error = inet_socket_getsockopt(&endpoint->tcp.inet, level, option, value, length);
		if (error == EOPNOTSUPP)
			return ENOPROTOOPT;
		if (error != 0)
			return error;
		return 0;
	}

	/* Only this protocol's own level is handled here. */
	if (socket == NULL || level != IPPROTO_TCP)
		return ENOPROTOOPT;

	/* The idle probing of the connection, each an int. */
	if (option == TCP_KEEPIDLE ||
	    option == TCP_KEEPINTVL ||
	    option == TCP_KEEPCNT) {
		if (value == NULL || length == NULL || *length < sizeof(enabled))
			return EINVAL;
		endpoint = tcp_endpoint(socket);
		enabled = tcp_keepalive_get(endpoint, option);
		kern_memcpy(value, &enabled, sizeof(enabled));
		*length = sizeof(enabled);

		/* Succeeded: the value is given. */
		return 0;
	}

	/* TCP_FASTOPEN: an int, 1 while it is on (and on an accepted connection whose SYN carried the option). */
	if (option == TCP_FASTOPEN) {
		endpoint = tcp_endpoint(socket);
		if (value == NULL || length == NULL || *length < sizeof(int))
			return EINVAL;

		/* Samples the socket's switch. */
		irq = spin_lock_irqsave(&socket->lock);

		enabled = endpoint->tcp.tfo_on != 0;

		spin_unlock_irqrestore(&socket->lock, irq);

		/* Gives it as an int. */
		kern_memcpy(value, &enabled, sizeof(enabled));
		*length = (socklen_t)sizeof(enabled);

		/* Succeeded: the switch is given. */
		return 0;
	}

	/* TCP_CONGESTION: the name and its NUL, cut to the length given (as FreeBSD gives it). */
	if (option == TCP_CONGESTION) {
		/* Only a TCP socket has a congestion control. */
		endpoint = tcp_endpoint(socket);
		if (endpoint == NULL)
			return ENOPROTOOPT;

		/* A place to put the name has to be given. */
		if (value == NULL || length == NULL)
			return EINVAL;

		/* Samples the congestion control the connection uses. */
		irq = spin_lock_irqsave(&socket->lock);

		cc = endpoint->tcp.cc;

		spin_unlock_irqrestore(&socket->lock, irq);

		/* Copies its name, no more of it than the length given. */
		name = tcp_cc_name(cc);
		name_length = kern_strlen(name) + 1U;
		if (name_length > *length)
			name_length = *length;
		kern_memcpy(value, name, name_length);
		*length = (socklen_t)name_length;

		/* Succeeded: the name is given. */
		return 0;
	}

	/* TCP_INFO: the connection's struct tcp_info, cut to the length given (as FreeBSD gives it). */
	if (option == TCP_INFO) {
		if (value == NULL || length == NULL)
			return EINVAL;

		/* Finds the connection the socket holds. */
		endpoint = tcp_endpoint(socket);

		/* Samples the connection at one moment. */
		now = sched_ticks();
		irq = spin_lock_irqsave(&socket->lock);

		tcp_info_fill_locked(endpoint, now, &info);

		spin_unlock_irqrestore(&socket->lock, irq);

		/* Copies no more of it than the length given. */
		copied = sizeof(info);
		if (copied > *length)
			copied = *length;

		/* Copies out what the caller has room for. */
		kern_memcpy(value, &info, copied);
		*length = (socklen_t)copied;

		/* Succeeded: the information is given. */
		return 0;
	}

	/* The other options are an int. */
	if (option != TCP_NODELAY && option != TCP_MAXUNACKTIME && option != TCP_MAXSEG)
		return ENOPROTOOPT;
	if (value == NULL || length == NULL || *length < sizeof(enabled))
		return EINVAL;

	endpoint = tcp_endpoint(socket);

	/* Handles a socket that is not a TCP endpoint. */
	if (endpoint == NULL)
		return ENOPROTOOPT;

	/*
	 * The option's value: TCP_NODELAY as set, TCP_MAXUNACKTIME in seconds,
	 * or TCP_MAXSEG as the size the connection sends now (before it has
	 * one, the cap set, or RFC 9293's default; Linux gives the same).
	 */
	irq = spin_lock_irqsave(&socket->lock);

	if (option == TCP_MAXUNACKTIME) {
		enabled = (int)endpoint->tcp.maxunack_seconds;
	} else if (option == TCP_MAXSEG) {
		user_mss = atomic_load_acquire(&endpoint->tcp.user_mss);
		enabled = (int)TCP_DEFAULT_MSS;
		if (endpoint->tcp.send_mss != 0) {
			enabled = (int)endpoint->tcp.send_mss;
		} else if (user_mss != 0) {
			enabled = (int)user_mss;
		}
	} else {
		enabled = endpoint->tcp.nodelay != 0;
	}

	spin_unlock_irqrestore(&socket->lock, irq);
	kern_memcpy(value, &enabled, sizeof(enabled));
	*length = sizeof(enabled);

	/* Reports successful completion. */
	return 0;
}

/* Converts a socket to its endpoint. */
static struct tcp_endpoint *
tcp_endpoint(
	struct socket *socket)
{
	return (struct tcp_endpoint *)socket;
}

/* Clears the peer address of an endpoint. */
static void
tcp_forget_peer(
	struct tcp_endpoint *endpoint)
{
	endpoint->tcp.inet.remote_address = 0;
	kern_memset(&endpoint->tcp.inet.remote6, 0, sizeof(endpoint->tcp.inet.remote6));
	endpoint->tcp.inet.scope6 = 0;
	endpoint->tcp.inet.remote_port = 0;
	endpoint->tcp.inet.inet_flags &= ~INET_SOCKET_CONNECTED;
}

/* Removes a child from its listener's half-open or accept queue. */
static void
tcp_listener_remove(
	struct tcp_endpoint *child)
{
	struct tcp_endpoint *listener;
	struct tcp_socket **link;
	struct tcp_socket *previous;
	unsigned long irq;

	previous = NULL;

	/* Ignores a child without a listener. */
	if (child == NULL || child->tcp.listener == NULL)
		return;
	listener = (struct tcp_endpoint *)child->tcp.listener;
	irq = spin_lock_irqsave(&listener->tcp.inet.socket.lock);

	/* Searches the half-open queue first. */
	for (link = &listener->tcp.half_open_head; *link != NULL;
	     link = &(*link)->queue_next) {
		if (*link == &child->tcp) {
			*link = child->tcp.queue_next;
			if (listener->tcp.half_open_count != 0)
				listener->tcp.half_open_count--;
			child->tcp.queue_next = NULL;
			child->tcp.listener = NULL;
			spin_unlock_irqrestore(&listener->tcp.inet.socket.lock, irq);
			return;
		}
	}

	/* Then the accept queue, fixing its tail. */
	for (link = &listener->tcp.accept_head; *link != NULL;
	     link = &(*link)->queue_next) {
		if (*link == &child->tcp) {
			*link = child->tcp.queue_next;
			if (listener->tcp.accept_tail == &child->tcp)
				listener->tcp.accept_tail = previous;
			if (listener->tcp.accept_count != 0)
				listener->tcp.accept_count--;
			child->tcp.queue_next = NULL;
			child->tcp.listener = NULL;
			spin_unlock_irqrestore(&listener->tcp.inet.socket.lock, irq);
			return;
		}

		previous = *link;
	}

	spin_unlock_irqrestore(&listener->tcp.inet.socket.lock, irq);
}

/*
 * Moves a child from its listener's half-open queue to its accept queue:
 * when its handshake completed, or, for a Fast Open child that took its
 * SYN's data, at once.  A child no longer half-open (that Fast Open child
 * at its handshake's end) stays where it is.
 */
static void
tcp_listener_established(
	struct tcp_endpoint *child)
{
	struct tcp_endpoint *listener;
	struct tcp_socket **link;
	unsigned long irq;
	int found;

	/* Ignores a child without a listener. */
	if (child == NULL || child->tcp.listener == NULL)
		return;
	listener = (struct tcp_endpoint *)child->tcp.listener;
	irq = spin_lock_irqsave(&listener->tcp.inet.socket.lock);

	/* Unlinks the child from the half-open queue. */
	found = 0;
	for (link = &listener->tcp.half_open_head; *link != NULL;
	     link = &(*link)->queue_next) {
		if (*link == &child->tcp) {
			*link = child->tcp.queue_next;
			if (listener->tcp.half_open_count != 0)
				listener->tcp.half_open_count--;

			/* Records that the child was found, and stops. */
			found = 1;
			break;
		}
	}

	/* One already on the accept queue, or accepted, stays. */
	if (!found) {
		spin_unlock_irqrestore(&listener->tcp.inet.socket.lock, irq);
		return;
	}

	/* Appends it to the accept queue and wakes the acceptors. */
	child->tcp.queue_next = NULL;
	if (listener->tcp.accept_tail != NULL)
		listener->tcp.accept_tail->queue_next = &child->tcp;
	else
		listener->tcp.accept_head = &child->tcp;
	listener->tcp.accept_tail = &child->tcp;
	listener->tcp.accept_count++;
	waitq_wake_all(&listener->tcp.inet.socket.accept_waitq);
	poll_notify();

	/* Tells the owner of a listener that asked to be told of a connection to accept. */
	socket_poll_notify(&listener->tcp.inet.socket);

	spin_unlock_irqrestore(&listener->tcp.inet.socket.lock, irq);
}

/*
 * Tests whether another socket conflicts with a candidate's local address.
 *
 * A strict check, which picks an ephemeral port, counts every socket on
 * the port.  Otherwise a candidate bound under SO_REUSEADDR passes over
 * the connections that hold the port -- one accepted from an earlier
 * listener, or one waiting out TIME_WAIT -- so that a server can listen
 * there again while they finish.  A listener, or a socket that is only
 * bound, still conflicts as before.
 *
 * Procedure referenced: FreeBSD 14.1 sys/netinet/in_pcb.c
 * (in_pcbbind_setup and in_pcblookup_local: under SO_REUSEADDR the
 * lookup is exact and passes over a pcb that has a foreign address).
 */
static int
tcp_port_in_use(
	const struct tcp_endpoint *candidate,
	int strict)
{
	const struct tcp_endpoint *endpoint;
	int connection;
	int conflict;

	/* Walks every other socket for one whose local endpoint overlaps the candidate's. */
	for (endpoint = tcp_sockets; endpoint != NULL; endpoint = endpoint->next) {
		/* The candidate does not conflict with itself. */
		if (endpoint == candidate)
			continue;

		/* A strict check ignores address reuse. */
		if (strict) {
			conflict = inet_socket_local_conflict(&endpoint->tcp.inet,
			    0,
			    &candidate->tcp.inet,
			    0);
			if (conflict)
				return 1;
			continue;
		}

		/* A bind under SO_REUSEADDR leaves the connections on the port alone. */
		connection = tcp_endpoint_is_connection(endpoint);
		if (connection) {
			if (candidate->tcp.inet.bind_reuse_address != 0)
				continue;
		}

		/* Otherwise the addresses and the reuse options of both sides decide. */
		conflict = inet_socket_local_conflict(&endpoint->tcp.inet,
		    endpoint->tcp.inet.bind_reuse_address,
		    &candidate->tcp.inet,
		    candidate->tcp.inet.bind_reuse_address);
		if (conflict)
			return 1;
	}

	/* Succeeded: no other socket holds the candidate's local endpoint. */
	return 0;
}

/*
 * Tells whether an endpoint is a connection: one that has a peer, from a
 * SYN sent or received until it is closed, or one closed that still
 * records the peer it had.  A listener or a socket that is only bound is
 * not.
 */
static int
tcp_endpoint_is_connection(
	const struct tcp_endpoint *endpoint)
{
	/* A listener waits for peers and has none of its own. */
	if (endpoint->tcp.state == TCP_LISTEN)
		return 0;

	/* Any state but CLOSED is a connection on its way up or down. */
	if (endpoint->tcp.state != TCP_CLOSED)
		return 1;

	/* A closed socket is one when it still records its peer. */
	if (endpoint->tcp.inet.remote_port != 0)
		return 1;

	/* Succeeded: a closed socket without a peer is not a connection. */
	return 0;
}

/*
 * Tells whether two connections have the same peer: the same port, and
 * the same address of the same family.
 */
static int
tcp_same_peer(
	const struct tcp_endpoint *left,
	const struct tcp_endpoint *right)
{
	int left_ipv4;
	int right_ipv4;
	int same;

	/* Peers on different ports are different peers. */
	if (left->tcp.inet.remote_port != right->tcp.inet.remote_port)
		return 0;

	/* A connection to an IPv4 peer and one to an IPv6 peer are different. */
	left_ipv4 = inet_socket_accepts_ipv4(&left->tcp.inet);
	right_ipv4 = inet_socket_accepts_ipv4(&right->tcp.inet);
	if (left_ipv4 != right_ipv4)
		return 0;

	/* Two IPv4 peers are the same when their addresses are. */
	if (left_ipv4) {
		if (left->tcp.inet.remote_address != right->tcp.inet.remote_address)
			return 0;
		return 1;
	}

	/* Two IPv6 peers likewise. */
	same = in6_equal(&left->tcp.inet.remote6, &right->tcp.inet.remote6);
	if (!same)
		return 0;

	/* Succeeded: the same peer. */
	return 1;
}

/*
 * Tells whether another connection already has the local endpoint and the
 * peer a connecting socket asks for; the caller holds the registry lock.
 *
 * A socket bound under SO_REUSEADDR may share its port with connections,
 * so connecting it to the peer of one of them would make two connections
 * that an incoming segment cannot tell apart.
 *
 * Procedure referenced: FreeBSD 14.1 sys/netinet/in_pcb.c
 * (in_pcbconnect_setup, the in_pcblookup_hash_locked check that refuses
 * an existing four-tuple with EADDRINUSE).
 */
static int
tcp_connection_duplicate_locked(
	const struct tcp_endpoint *candidate)
{
	const struct tcp_endpoint *endpoint;
	int connection;
	int overlap;
	int same;

	/* Walks every other connection for one with the same four-tuple. */
	for (endpoint = tcp_sockets; endpoint != NULL; endpoint = endpoint->next) {
		/* The candidate is not a duplicate of itself. */
		if (endpoint == candidate)
			continue;

		/* Only a connection carries a four-tuple. */
		connection = tcp_endpoint_is_connection(endpoint);
		if (!connection)
			continue;

		/* The local port, and local addresses that are equal or a wildcard. */
		overlap = inet_socket_local_conflict(&endpoint->tcp.inet,
		    0,
		    &candidate->tcp.inet,
		    0);
		if (!overlap)
			continue;

		/* And the same peer. */
		same = tcp_same_peer(endpoint, candidate);
		if (same)
			return 1;
	}

	/* Succeeded: the four-tuple is free. */
	return 0;
}

/* Assigns a free ephemeral port; the caller holds the registry lock. */
static int
tcp_allocate_port_locked(
	struct tcp_endpoint *endpoint)
{
	unsigned attempts;
	uint16_t port;

	/* Tries successive ephemeral ports, wrapping within the range. */
	for (attempts = 0; attempts < 16384U; attempts++) {
		port = next_ephemeral;
		next_ephemeral++;
		if (next_ephemeral < TCP_EPHEMERAL_FIRST)
			next_ephemeral = TCP_EPHEMERAL_FIRST;
		endpoint->tcp.inet.local_port = port;
		if (!tcp_port_in_use(endpoint, 1)) {
			endpoint->tcp.inet.inet_flags |= INET_SOCKET_BOUND;
			return 0;
		}

		endpoint->tcp.inet.local_port = 0;
	}

	return EADDRINUSE;
}

/* Finds the output device and source address for an endpoint's peer. */
static int
tcp_route(
	struct tcp_endpoint *endpoint,
	struct net_device **device,
	uint32_t *source)
{
	struct net_route route;
	struct net_device *output;
	uint32_t address;
	int have_route;
	int lookup;
	int error;

	/*
	 * A bound interface wins over the route's device, so the route is
	 * looked up only without one: a connection remembers the interface of
	 * its first segment, and every later segment goes by it.  A connection
	 * that already has its local address (one accepted on a listener of
	 * every address) prefers a route of the interface that holds it, so
	 * that its segments leave by the interface its peer reached.
	 */
	have_route = 0;
	if (endpoint->tcp.inet.ifindex == 0) {
		lookup = route_lookup_source_ref(endpoint->tcp.inet.remote_address,
						 endpoint->tcp.inet.local_address,
						 &route);
		if (lookup == 0)
			have_route = 1;
	}
	if (endpoint->tcp.inet.ifindex != 0)
		output = net_device_find_by_index_ref(endpoint->tcp.inet.ifindex);
	else if (have_route)
		output = route.device;
	else
		output = NULL;
	if (endpoint->tcp.inet.ifindex == 0 && output != NULL)
		route.device = NULL;
	if (have_route)
		route_release(&route);
	if (output == NULL)
		return ENETUNREACH;

	/*
	 * Takes the device's address as the source and remembers the
	 * interface.  A connection with a local address keeps it as the
	 * source whichever device sends: it is the address the peer knows the
	 * connection by, which need not be the device's when the route left
	 * the interface that holds it.
	 */
	error = inet_interface_address(output, &address, NULL, NULL);
	if (error != 0) {
		net_device_release(output);
		return error;
	}

	endpoint->tcp.inet.ifindex = output->ifindex;
	if (endpoint->tcp.inet.local_address == 0)
		endpoint->tcp.inet.local_address = address;
	*source = endpoint->tcp.inet.local_address;
	*device = output;
	return 0;
}

/*
 * Takes the way the connection's last lookup found, when nothing has
 * changed since: the bound interface (with a reference), the source and
 * the next hop.  Reports 0 when there is none to take, and the caller
 * looks it up.
 */
static int
tcp_route_cached(
	struct tcp_endpoint *endpoint,
	struct net_device **device,
	uint32_t *source,
	uint32_t *next_hop)
{
	struct net_device *output;
	unsigned long irq;
	unsigned ifindex;
	int valid;

	/* What was kept, while the table and the addresses are as they were. */
	irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

	valid = endpoint->tcp.route_cached != 0 &&
	    endpoint->tcp.route_generation_seen == route_generation();
	*source = endpoint->tcp.route_source;
	*next_hop = endpoint->tcp.route_next_hop;
	ifindex = endpoint->tcp.inet.ifindex;

	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);

	/* Nothing kept, or something changed. */
	if (!valid || ifindex == 0)
		return 0;

	/* The interface, when it is still there. */
	output = net_device_find_by_index_ref(ifindex);
	if (output == NULL)
		return 0;

	/* Succeeded: the way the segment goes. */
	*device = output;
	return 1;
}

/*
 * Keeps the way a lookup found for the connection's later segments: the
 * source and the route's next hop through the device, with the count of
 * changes read before the lookup (generation).  A peer that is one of
 * this host's own addresses, or one no route reaches through the device,
 * is not kept.
 */
static void
tcp_route_remember(
	struct tcp_endpoint *endpoint,
	struct net_device *device,
	uint32_t source,
	unsigned long generation)
{
	struct net_route route;
	unsigned long irq;
	uint32_t destination;
	uint32_t next_hop;
	uint32_t tso_bytes;
	uint32_t tso_segments;
	unsigned tso;
	int local;
	int error;

	/* A peer of this host's own goes round the loopback device: nothing kept. */
	destination = endpoint->tcp.inet.remote_address;
	local = inet_address_is_local(destination);
	if (local)
		return;

	/* The next hop: the route's gateway, else the peer itself. */
	error = route_lookup_device_ref(destination, device, &route);
	if (error != 0)
		return;
	next_hop = destination;
	if (route.gateway != 0)
		next_hop = route.gateway;
	route_release(&route);

	/*
	 * What the device takes of TSO: a TSO packet of IPv4 needs it to send
	 * scattered pieces, cut them and fill both checksums.
	 */
	tso_bytes = 0;
	tso_segments = 0;
	tso = NET_DEVICE_CAP_SG | NET_DEVICE_CAP_TSO4 | NET_DEVICE_CAP_TX_CSUM_IPV4_TCP;
	if ((device->capabilities & tso) == tso && device->tso_max_segments > 1U) {
		tso_bytes = device->tso_max_bytes;
		tso_segments = device->tso_max_segments;
	}

	/* Kept for the segments after, with the count it holds for. */
	irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

	endpoint->tcp.route_cached = 1;
	endpoint->tcp.route_generation_seen = generation;
	endpoint->tcp.route_source = source;
	endpoint->tcp.route_next_hop = next_hop;
	endpoint->tcp.route_tso_bytes = tso_bytes;
	endpoint->tcp.route_tso_segments = tso_segments;
	endpoint->tcp.route_tso_ecn = (device->capabilities & NET_DEVICE_CAP_TSO_ECN) != 0;

	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);
}

/*
 * Finds the output device (NULL: the route's) and the source address for
 * an IPv6 endpoint's peer: the bound interface, or the one a
 * link-local peer is on, and the bound address or the one chosen (RFC 6724),
 * which the endpoint then keeps.
 */
static int
tcp6_route(
	struct tcp_endpoint *endpoint,
	struct net_device **device,
	struct in6_addr *source)
{
	struct net_device *output;
	struct in6_addr chosen;
	unsigned ifindex;
	int linklocal;
	int unspecified;
	int error;

	/* The interface asked for. */
	ifindex = endpoint->tcp.inet.ifindex;
	linklocal = in6_is_linklocal(&endpoint->tcp.inet.remote6);
	if (ifindex == 0 && linklocal)
		ifindex = endpoint->tcp.inet.scope6;
	output = NULL;
	if (ifindex != 0) {
		output = net_device_find_by_index_ref(ifindex);
		if (output == NULL)
			return ENETUNREACH;
	}

	/* The way to the peer, and the source it would take. */
	error = ipv6_route_source(output, &endpoint->tcp.inet.remote6, &chosen, NULL);
	if (error != 0) {
		if (output != NULL)
			net_device_release(output);
		return error;
	}

	/* The endpoint keeps the first source, as its name and its connection's. */
	unspecified = in6_is_unspecified(&endpoint->tcp.inet.local6);
	if (unspecified)
		endpoint->tcp.inet.local6 = chosen;
	*source = endpoint->tcp.inet.local6;
	*device = output;

	/* Succeeded: the device (or NULL) and the source. */
	return 0;
}

/*
 * Takes the way the connection's last IPv6 lookup found, while nothing
 * has changed since: the interface (with a reference), the source, and
 * the next hop, hop limit and MTU.  Reports 0 when there is none to take,
 * and the caller looks it up.
 */
static int
tcp6_route_cached(
	struct tcp_endpoint *endpoint,
	struct net_device **device,
	struct in6_addr *source,
	struct ipv6_way *way)
{
	struct net_device *output;
	unsigned long generation;
	unsigned long irq;
	unsigned ifindex;
	int valid;

	/* What was kept, while the table and the addresses are as they were. */
	irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

	generation = route_generation();
	valid = 0;
	if (endpoint->tcp.route_cached != 0 && endpoint->tcp.route_generation_seen == generation)
		valid = 1;
	*source = endpoint->tcp.inet.local6;
	way->next_hop = endpoint->tcp.route_next_hop6;
	way->hop_limit = endpoint->tcp.route_hop_limit;
	way->mtu = endpoint->tcp.route_mtu;
	ifindex = endpoint->tcp.route_ifindex;

	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);

	/* Nothing kept, or something changed. */
	if (!valid || ifindex == 0)
		return 0;

	/* The interface, when it is still there. */
	output = net_device_find_by_index_ref(ifindex);
	if (output == NULL)
		return 0;

	/* Succeeded: the way the segment goes. */
	*device = output;
	return 1;
}

/*
 * Keeps the way an IPv6 lookup found for the connection's later
 * segments: the interface the route goes out of, its next hop, hop limit
 * and MTU, with the count of changes read before the lookup (generation).  device (may
 * be NULL) is the interface the lookup was asked for.  A peer that is one
 * of this host's own addresses, or one no route reaches, is not kept.
 */
static void
tcp6_route_remember(
	struct tcp_endpoint *endpoint,
	struct net_device *device,
	unsigned long generation)
{
	struct net_device *output;
	struct ipv6_way way;
	unsigned long irq;
	unsigned ifindex;
	int error;

	/* The way to the peer; the host's own and an unreachable peer give none. */
	error = ipv6_route_way(device, &endpoint->tcp.inet.remote6, &output, &way);
	if (error != 0)
		return;
	ifindex = output->ifindex;
	net_device_release(output);

	/* Kept for the segments after, with the count it holds for. */
	irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

	endpoint->tcp.route_cached = 1;
	endpoint->tcp.route_generation_seen = generation;
	endpoint->tcp.route_ifindex = ifindex;
	endpoint->tcp.route_next_hop6 = way.next_hop;
	endpoint->tcp.route_hop_limit = way.hop_limit;
	endpoint->tcp.route_mtu = way.mtu;
	endpoint->tcp.route_tso_bytes = 0;
	endpoint->tcp.route_tso_segments = 0;
	endpoint->tcp.route_tso_ecn = 0;

	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);
}

/*
 * Transmits one segment with an explicit sequence number and counts it.
 *
 * Every segment this end sends goes through here, so the counts of
 * net.tcpstats see each one: sent, or failed on its way to the device (an
 * acknowledgement or a resend that is then lost, as on the wire).  The
 * caller holds no socket lock, which the counting takes.
 */
static int
tcp_send_segment_at(
	struct tcp_endpoint *endpoint,
	uint32_t sequence,
	uint8_t flags,
	const void *data,
	size_t length)
{
	int error;

	/* Sends the segment whatever it tells. */
	error = tcp_send_segment_news(endpoint, sequence, flags, data, length, 0);
	if (error != 0)
		return error;

	/* Succeeded: the segment went. */
	return 0;
}

/*
 * Transmits one segment as tcp_send_segment_at does, as output asks
 * (TCP_OUTPUT_*): with TCP_OUTPUT_NEWS_ONLY, a pure acknowledgement that
 * would repeat the last segment's acknowledgement and window is not sent
 * (EALREADY) and not counted.
 */
static int
tcp_send_segment_news(
	struct tcp_endpoint *endpoint,
	uint32_t sequence,
	uint8_t flags,
	const void *data,
	size_t length,
	unsigned output)
{
	unsigned long irq;
	int error;

	/* Builds and hands the segment to the device. */
	error = tcp_output_segment(endpoint, sequence, flags, data, length, NULL, output);

	/* One that would have told nothing new did not go. */
	if (error == EALREADY)
		return error;

	/* Counts the segment and, when it went, a closed window it told of. */
	irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

	if (error != 0) {
		endpoint->tcp.counters.segment_send_failures++;
	} else {
		endpoint->tcp.counters.segments_out++;
		if (endpoint->tcp.advertised_window == 0)
			endpoint->tcp.counters.zero_windows_out++;

		/* Every segment acknowledges what was received: no acknowledgement is owed any more, nor one for CE marks. */
		endpoint->tcp.ack_owed = 0;
		endpoint->tcp.ecn_ce_unacked = 0;
	}

	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);

	/* Reports why the segment did not go. */
	if (error != 0)
		return error;

	/* Succeeded: the device has the segment. */
	return 0;
}

/*
 * Transmits an entry's payload as segments of the connection's size: one,
 * or several when the size was lowered after it was queued (a Packet Too
 * Big).  Only the last carries the entry's FIN and PSH, and only the first
 * its CWR.  It stops at the first piece that does not go and reports that
 * piece's error, with in *taken how many bytes the device took before it:
 * length when every piece went, 0 when the first did not.  A caller that
 * finds an error with taken above 0 has the rest of the entry to send
 * again (tcp_owe_tail_locked) when the refusal passes by waiting, and
 * otherwise takes the rest as lost on the wire.  output is
 * tcp_output_segment's (TCP_OUTPUT_NEW_DATA for an entry's first
 * sending).  The caller holds no socket lock.
 */
static int
tcp_send_segment_cut(
	struct tcp_endpoint *endpoint,
	uint32_t sequence,
	uint8_t flags,
	const void *data,
	size_t length,
	unsigned output,
	size_t *taken)
{
	const uint8_t *bytes;
	unsigned long irq;
	uint32_t mss;
	size_t offset;
	size_t piece;
	uint8_t piece_flags;
	int error;

	/* The connection's segment size now. */
	irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

	mss = tcp_segment_size_locked(endpoint);

	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);

	/* One segment holds it. */
	if (length <= mss) {
		error = tcp_send_segment_news(endpoint, sequence, flags, data, length, output);
		*taken = 0;
		if (error == 0)
			*taken = length;
		return error;
	}

	/* Several, in order, up to the first that does not go. */
	bytes = data;
	offset = 0;
	error = 0;
	while (offset < length) {
		piece = length - offset;
		piece_flags = flags;
		if (piece > mss) {
			piece = mss;
			piece_flags = (uint8_t)(flags & ~(TCP_FIN | TCP_PSH));
		}

		/* Sends the piece; a failure stops the call there, with the bytes before it taken. */
		error = tcp_send_segment_news(endpoint, sequence + (uint32_t)offset, piece_flags, bytes + offset, piece, output);
		if (error != 0) {
			*taken = offset;
			return error;
		}
		offset += piece;
		flags = (uint8_t)(flags & ~TCP_CWR);
	}

	/* Succeeded: every piece went. */
	*taken = length;
	return 0;
}

/*
 * Notes that the tail of a sent entry's latest sending, from sequence
 * start, was refused by the device or the pool, so that the output retry
 * sends it (tcp_send_unsent) before the unsent entries: the entry holding
 * start is marked with the tail's offset and the retry is set as for a
 * refused segment.  Nothing is noted when no sent entry holds start (an
 * acknowledgement or a reset took it first).  The caller holds the socket
 * lock.
 */
static void
tcp_owe_tail_locked(
	struct tcp_endpoint *endpoint,
	uint32_t start,
	enum tcp_refusal refusal,
	uint64_t now)
{
	struct tcp_pending *entry;
	unsigned position;
	unsigned sent;
	int inside;

	/* The sent entry the tail starts inside. */
	sent = tcp_sent_count_locked(endpoint);
	for (position = 0; position < sent; position++) {
		entry = &endpoint->tcp.send_queue[tcp_send_slot(endpoint, position)];
		if (entry->length == 0)
			continue;
		if (!tcp_sequence_before(entry->sequence, start))
			continue;
		inside = tcp_sequence_before(start, entry->sequence + entry->length);
		if (!inside)
			continue;

		/* Owed from there, and the output retry set for it. */
		entry->owed_offset = (uint16_t)(start - entry->sequence);
		endpoint->tcp.send_owed = 1;
		endpoint->tcp.counters.send_refused++;
		tcp_output_refused_locked(endpoint, refusal, 1, now);
		return;
	}
}

/*
 * Transmits a segment whose payload is a packet of its own, the carrier,
 * whose reference passes to the output, and counts it: a segment's copy
 * in the send ring, which carries its first transmission (the headers go
 * into its headroom, in front of the payload).  The caller holds no
 * socket lock, which the counting takes.
 */
static int
tcp_send_segment_carried(
	struct tcp_endpoint *endpoint,
	uint32_t sequence,
	uint8_t flags,
	struct packet_buf *carrier)
{
	unsigned long irq;
	int error;

	/* Builds the segment around the payload, its first sending, and hands it to the device. */
	error = tcp_output_segment(endpoint, sequence, flags, NULL, 0, carrier, TCP_OUTPUT_NEW_DATA | TCP_OUTPUT_RETRIED);

	/* Counts the segment as tcp_send_segment_at does. */
	irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

	if (error != 0) {
		endpoint->tcp.counters.segment_send_failures++;
	} else {
		endpoint->tcp.counters.segments_out++;
		if (endpoint->tcp.advertised_window == 0)
			endpoint->tcp.counters.zero_windows_out++;

		/* Every segment acknowledges what was received: no acknowledgement is owed any more, nor one for CE marks. */
		endpoint->tcp.ack_owed = 0;
		endpoint->tcp.ecn_ce_unacked = 0;
	}

	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);

	/* Reports why the segment did not go. */
	if (error != 0)
		return error;

	/* Succeeded: the device has the segment. */
	return 0;
}

/*
 * Fills one net.tcpstats entry from a socket, under its lock.
 *
 * now is the tick of the reading, which the time left of the
 * retransmission deadline is measured from.  The sequence numbers are given
 * to the superuser only: with them and the addresses, a
 * process could put data or a reset into another user's connection.
 */
static void
tcp_stats_fill_locked(
	const struct tcp_endpoint *endpoint,
	uint64_t now,
	int superuser,
	struct tcp_stats_entry *entry)
{
	const struct tcp_socket *tcp;
	const struct socket *socket;
	const struct tcp_counters *counters;
	uint32_t sent_end;
	unsigned sent;
	uint64_t rto;
	uint64_t timeout;
	int ipv6;

	/* The parts of the endpoint read, and an entry with every field not kept 0. */
	tcp = &endpoint->tcp;
	socket = &tcp->inet.socket;
	counters = &tcp->counters;
	kern_memset(entry, 0, sizeof(*entry));

	/* What has been handed to the device, which unsent segments are not part of. */
	sent_end = tcp_sent_end_locked(endpoint);
	sent = tcp_sent_count_locked(endpoint);

	/* The addresses: IPv6 for a socket that speaks it, else IPv4 in network order. */
	ipv6 = inet_socket_speaks_ipv6(&tcp->inet);
	if (ipv6) {
		entry->family = TCP_STATS_FAMILY_INET6;
		kern_memcpy(entry->local_address, tcp->inet.local6.s6_addr, 16U);
		kern_memcpy(entry->remote_address, tcp->inet.remote6.s6_addr, 16U);
	} else {
		entry->family = TCP_STATS_FAMILY_INET;
		wire_put32(entry->local_address, tcp->inet.local_address);
		wire_put32(entry->remote_address, tcp->inet.remote_address);
	}

	/* The state, the ports, and the parts of TCP this stack keeps (none yet beyond the base). */
	entry->state = (uint32_t)tcp->state;
	entry->features = 0;
	entry->local_port = tcp->inet.local_port;
	entry->remote_port = tcp->inet.remote_port;

	/*
	 * The sequence numbers, for the superuser only; TCP_STATS_HAVE_SEQUENCE
	 * tells a reader they are given, so their 0 otherwise means "not given".
	 */
	if (superuser) {
		entry->features |= TCP_STATS_HAVE_SEQUENCE;
		entry->send_unacknowledged = tcp->send_unacknowledged;
		entry->send_next = sent_end;
		entry->receive_next = tcp->receive_next;
	}

	/* The send side: the peer's window, and the ring that holds what is in flight and what waits unsent. */
	entry->send_window = tcp->peer_window;

	/* Window scaling, when both ends offered it (RFC 7323). */
	if (tcp->wscale_on != 0)
		entry->features |= TCP_STATS_HAVE_WSCALE;
	entry->in_flight_bytes = sent_end - tcp->send_unacknowledged;
	entry->send_segments = tcp->send_count;
	entry->send_ring = tcp->send_capacity;
	entry->send_mss = tcp_segment_size_locked(endpoint);

	/* The congestion window and the slow start threshold (RFC 5681), once the connection has them. */
	if (tcp->cwnd != 0) {
		entry->features |= TCP_STATS_HAVE_CWND;
		entry->cwnd = tcp->cwnd;
		entry->ssthresh = tcp->ssthresh;
	}

	/* The congestion control, and CUBIC's memory of the last loss and its epoch. */
	entry->features |= TCP_STATS_HAVE_CC;
	entry->cc = TCP_STATS_CC_RENO;
	if (tcp->cc == TCP_CC_CUBIC) {
		entry->cc = TCP_STATS_CC_CUBIC;
		entry->cubic_w_max_kb = tcp->cubic_w_max / 1024U;
		entry->cubic_k_ms = tcp->cubic_k_ms;
	}

	/* BBR's state, the bandwidth its model uses, and its least round trip (version 4). */
	if (tcp->cc == TCP_CC_BBR) {
		entry->cc = TCP_STATS_CC_BBR;
		entry->features |= TCP_STATS_HAVE_BBR;
		entry->bbr_state = tcp->bbr.state;
		entry->bbr_bandwidth = tcp->bbr.bw;
		if (tcp->bbr.min_rtt_us != UINT32_MAX)
			entry->bbr_min_rtt_us = tcp->bbr.min_rtt_us;
	}

	/* The window was full in this window of data: it limits the sending. */
	if (tcp->cwnd_limited != 0)
		entry->cwnd_state |= TCP_STATS_CWND_BLOCKED;

	/* A CUBIC epoch runs. */
	if (tcp->cubic_epoch_started != 0)
		entry->cwnd_state |= TCP_STATS_CWND_EPOCH;

	/* CUBIC finds the window after a timeout at the next epoch's start. */
	if (tcp->cubic_after_timeout != 0)
		entry->cwnd_state |= TCP_STATS_CWND_AFTER_TIMEOUT;

	/*
	 * The round-trip estimate (srtt_us and rttvar_us mean
	 * nothing while rtt_samples is 0), and the retransmission timer: how
	 * many times its timeout is doubled (timeouts since the last valid
	 * sample), the timeout it waits now (up to 60 seconds), and what is
	 * left of it.
	 */
	entry->features |= TCP_STATS_HAVE_RTT;
	entry->srtt_us = tcp->srtt_us;
	entry->rttvar_us = tcp->rttvar_us;
	rto = tcp_rto_locked(endpoint);
	timeout = tcp_backoff_timeout(rto, tcp->rto_backoff);
	entry->rtt_samples = tcp->rtt_samples;
	entry->backoff = tcp->rto_backoff;
	entry->rto_ms = (uint32_t)kern_ticks_to_ms(timeout);

	/* The time left of a deadline still ahead; one due or none is 0. */
	if (sent != 0 && tcp->retransmit_deadline > now)
		entry->retransmit_in_ms = (uint32_t)kern_ticks_to_ms(tcp->retransmit_deadline - now);

	/* The receive side: what the peer may send, and what waits for the reader. */
	entry->receive_window = tcp->advertised_window;
	entry->reorder_segments = tcp->reorder_count;
	entry->receive_packets = (uint32_t)socket->receive_packets;
	entry->receive_bytes = (uint32_t)socket->receive_bytes;
	entry->receive_limit_bytes = (uint32_t)socket->receive_hiwat_bytes;

	/* The segment size the SYN offered (the default of the family before one went). */
	entry->receive_mss = tcp->receive_mss;
	if (entry->receive_mss == 0) {
		if (ipv6)
			entry->receive_mss = TCP_RECEIVE_MSS6;
		else
			entry->receive_mss = TCP_RECEIVE_MSS;
	}

	/* The counts since the socket was created. */
	entry->segments_out = counters->segments_out;
	entry->segments_in = counters->segments_in;
	entry->data_segments_out = counters->data_segments_out;
	entry->data_bytes_out = counters->data_bytes_out;
	entry->data_bytes_in = counters->data_bytes_in;
	entry->retransmit_segments = counters->retransmit_segments;
	entry->retransmit_bytes = counters->retransmit_bytes;
	entry->immediate_resends = counters->immediate_resends;
	entry->send_refused = counters->send_refused;
	entry->send_buffer_sleeps = counters->send_buffer_sleeps;
	entry->segment_send_failures = counters->segment_send_failures;
	entry->acks_in = counters->acks_in;
	entry->duplicate_acks_in = counters->duplicate_acks_in;
	entry->acks_outside = counters->acks_outside;
	entry->zero_windows_in = counters->zero_windows_in;
	entry->zero_windows_out = counters->zero_windows_out;
	entry->window_updates_out = counters->window_updates_out;
	entry->old_segments_in = counters->old_segments_in;
	entry->out_of_order_in = counters->out_of_order_in;
	entry->out_of_order_kept = counters->out_of_order_kept;
	entry->receive_refused = counters->receive_refused;

	/* Fast retransmits. */
	entry->features |= TCP_STATS_HAVE_FAST_RETRANSMIT;
	entry->fast_retransmits = counters->fast_retransmits;

	/* The loss recovery counts (version 3). */
	entry->features |= TCP_STATS_HAVE_RECOVERY;
	entry->tlp_probes = counters->tlp_probes;
	entry->tlp_repairs = counters->tlp_repairs;
	entry->rack_lost = counters->rack_lost;
	entry->sack_recoveries = counters->sack_recoveries;
	entry->undo_events = counters->undo_events;
	entry->spurious_rtos = counters->spurious_rtos;
	entry->dsacks_in = counters->dsacks_in;
	entry->hystart_exits = counters->hystart_exits;
	entry->pacing_waits = counters->pacing_waits;
	entry->paws_drops = counters->paws_drops;
	entry->pmtu_changes = counters->pmtu_changes;

	/* What ECN the ends agreed, and its counts (version 4). */
	entry->features |= TCP_STATS_HAVE_ECN;
	entry->ecn_state = tcp->ecn_on;
	entry->ce_in = counters->ce_in;
	entry->ce_delivered = counters->ce_delivered;
	entry->cwr_out = counters->cwr_out;
	entry->ecn_cuts = counters->ecn_cuts;

	/* SYN cookies (a listener's) and Fast Open (a connection's) (version 4). */
	entry->features |= TCP_STATS_HAVE_SYNCOOKIES | TCP_STATS_HAVE_FASTOPEN;
	entry->syncookies_sent = counters->syncookies_sent;
	entry->syncookies_accepted = counters->syncookies_accepted;
	entry->syncookies_refused = counters->syncookies_refused;
	entry->fastopen_cookies_sent = counters->fastopen_cookies_sent;
	entry->fastopen_data_accepted = counters->fastopen_data_accepted;
	entry->fastopen_fallbacks = counters->fastopen_fallbacks;

	/* The offloads: TSO packets sent, segments GRO merged (version 4). */
	entry->features |= TCP_STATS_HAVE_OFFLOAD;
	entry->tso_frames = counters->tso_frames;
	entry->gro_merges = counters->gro_merges;

	/* What the devices hold of it, the bound they set on it and the share of the pacing rate (version 5). */
	entry->features |= TCP_STATS_HAVE_TSQ;
	entry->tsq_held = atomic_load_acquire(&endpoint->tcp.tsq_state) & TCP_TSQ_BYTES;
	entry->tsq_ceiling = tcp_tsq_ceiling_locked(endpoint);
	entry->tsq_rate_shift = atomic_raw_load_relaxed(&endpoint->tcp.tsq_rate_shift);
}

/*
 * Gives the state the connection is in as FreeBSD numbers it (TCPS_*),
 * for TCP_INFO.
 */
static uint8_t
tcp_info_state(
	enum tcp_state state)
{
	/* Each of this stack's states, by its FreeBSD number. */
	switch (state) {
	case TCP_LISTEN:
		return TCPS_LISTEN;
	case TCP_SYN_SENT:
		return TCPS_SYN_SENT;
	case TCP_SYN_RECEIVED:
		return TCPS_SYN_RECEIVED;
	case TCP_ESTABLISHED:
		return TCPS_ESTABLISHED;
	case TCP_FIN_WAIT_1:
		return TCPS_FIN_WAIT_1;
	case TCP_FIN_WAIT_2:
		return TCPS_FIN_WAIT_2;
	case TCP_CLOSE_WAIT:
		return TCPS_CLOSE_WAIT;
	case TCP_LAST_ACK:
		return TCPS_LAST_ACK;
	case TCP_TIME_WAIT:
		return TCPS_TIME_WAIT;
	case TCP_CLOSING:
		return TCPS_CLOSING;
	default:
		break;
	}

	/* Closed. */
	return TCPS_CLOSED;
}

/*
 * Counts the blocks the segments kept ahead of a gap make, which this
 * end's SACK option reports: segments that touch or overlap make one.
 * The caller holds the socket lock.
 */
static uint32_t
tcp_info_sack_blocks_locked(
	const struct tcp_endpoint *endpoint)
{
	const struct tcp_socket *tcp = &endpoint->tcp;
	unsigned index;
	uint32_t blocks;
	uint32_t end;
	uint32_t entry_end;
	int joins;
	int longer;

	/* The kept segments, lowest first; a gap before one starts a block. */
	blocks = 0;
	end = 0;
	for (index = 0; index < tcp->reorder_count; index++) {
		joins = 0;
		if (index != 0)
			joins = tcp_sequence_at_or_before(tcp->reorder_sequence[index], end);

		/* Starts a new block when this one does not join the last. */
		if (!joins) {
			blocks++;
			end = tcp->reorder_sequence[index];
		}

		/* The block reaches the further end. */
		entry_end = tcp->reorder_sequence[index] + tcp->reorder_length[index];
		longer = tcp_sequence_before(end, entry_end);
		if (longer)
			end = entry_end;
	}

	/* Reports the count. */
	return blocks;
}

/*
 * Converts ticks to the microseconds TCP_INFO gives, at most what its
 * fields hold.
 */
static uint32_t
tcp_info_us(
	uint64_t ticks)
{
	uint64_t microseconds;

	/* The time, held to the field. */
	microseconds = kern_ticks_to_us(ticks);
	if (microseconds > UINT32_MAX)
		microseconds = UINT32_MAX;

	/* Succeeded: the saturated microseconds. */
	return (uint32_t)microseconds;
}

/*
 * Fills TCP_INFO's struct tcp_info (FreeBSD's layout, <uapi/tcp-info.h>)
 * from the fields net.tcpstats reads too; the ones this TCP does not keep
 * stay 0.  The caller holds the socket lock.
 */
static void
tcp_info_fill_locked(
	struct tcp_endpoint *endpoint,
	uint64_t now,
	struct tcp_info *info)
{
	const struct tcp_socket *tcp = &endpoint->tcp;
	const struct tcp_counters *counters = &endpoint->tcp.counters;
	uint64_t rto;
	uint64_t timeout;
	int ipv6;

	/* Nothing is kept but what is filled below. */
	kern_memset(info, 0, sizeof(*info));

	/* The state and the options both ends agreed on. */
	info->tcpi_state = tcp_info_state(tcp->state);
	if (tcp->ts_on != 0)
		info->tcpi_options |= TCPI_OPT_TIMESTAMPS;

	/* Reports SACK when it was negotiated. */
	if (tcp->sack_on != 0)
		info->tcpi_options |= TCPI_OPT_SACK;

	/* Reports the window scales when they were negotiated. */
	if (tcp->wscale_on != 0) {
		info->tcpi_options |= TCPI_OPT_WSCALE;
		info->tcpi_snd_wscale = (uint8_t)(tcp->peer_wscale & 0x0fU);
		info->tcpi_rcv_wscale = (uint8_t)(tcp->receive_wscale & 0x0fU);
	}

	/*
	 * ECN: the option bits, the CE packets received and reported, and
	 * under Accurate ECN the payload bytes by codepoint, received and as
	 * the peer's option reported them (less the counters' first values).
	 */
	if (tcp->ecn_on != TCP_ECN_STATE_NONE)
		info->tcpi_options |= TCPI_OPT_ECN;

	/* Fast Open, while TCP_FASTOPEN is on (as FreeBSD reports TF_FASTOPEN). */
	if (tcp->tfo_on != 0)
		info->tcpi_options |= TCPI_OPT_TFO;

	/* Reports the CE packets and, under Accurate ECN, the byte counters. */
	info->tcpi_received_ce = (uint32_t)tcp->counters.ce_in;
	info->tcpi_delivered_ce = (uint32_t)tcp->counters.ce_delivered;
	if (tcp->ecn_on == TCP_ECN_STATE_ACCURATE) {
		info->tcpi_options |= TCPI_OPT_ACE;
		info->__tcpi_delivered_e1_bytes = tcp->ecn_s_e1b - TCP_ACCECN_E1B_START;
		info->__tcpi_delivered_e0_bytes = tcp->ecn_s_e0b - TCP_ACCECN_E0B_START;
		info->__tcpi_delivered_ce_bytes = tcp->ecn_s_ceb;
		info->__tcpi_received_e1_bytes = tcp->ecn_bytes_e1;
		info->__tcpi_received_e0_bytes = tcp->ecn_bytes_e0;
		info->__tcpi_received_ce_bytes = tcp->ecn_bytes_ce;
	}

	/* The timeout as it stands, doubled by the timeouts since the last sample. */
	rto = tcp_rto_locked(endpoint);
	timeout = tcp_backoff_timeout(rto, tcp->rto_backoff);
	info->tcpi_rto = tcp_info_us(timeout);

	/* The segment sizes: what goes now, and what this end's SYN offered. */
	info->tcpi_snd_mss = tcp_segment_size_locked(endpoint);
	info->tcpi_rcv_mss = tcp->receive_mss;
	if (info->tcpi_rcv_mss == 0) {
		ipv6 = inet_socket_speaks_ipv6(&tcp->inet);
		info->tcpi_rcv_mss = TCP_RECEIVE_MSS;
		if (ipv6)
			info->tcpi_rcv_mss = TCP_RECEIVE_MSS6;
	}

	/* The time since payload last came. */
	if (tcp->last_data_in_ticks != 0 && now > tcp->last_data_in_ticks)
		info->tcpi_last_data_recv = tcp_info_us(now - tcp->last_data_in_ticks);

	/* The round trip (nothing before a sample). */
	if (tcp->rtt_samples != 0) {
		info->tcpi_rtt = tcp->srtt_us;
		info->tcpi_rttvar = tcp->rttvar_us;
	}

	/* The least round trip of the last five minutes. */
	info->tcpi_rttmin = tcp->rack_min_rtt_us;

	/* The windows. */
	info->tcpi_snd_ssthresh = tcp->ssthresh;
	info->tcpi_snd_cwnd = tcp->cwnd;
	info->tcpi_rcv_space = tcp->advertised_window;
	info->tcpi_snd_wnd = tcp->peer_window;

	/* The sequence numbers. */
	info->tcpi_snd_una = tcp->send_unacknowledged;
	info->tcpi_snd_nxt = tcp_sent_end_locked(endpoint);
	info->tcpi_snd_max = tcp->send_max;
	info->tcpi_rcv_nxt = tcp->receive_next;
	if (tcp->receive_edge_set != 0)
		info->tcpi_rcv_adv = tcp->receive_edge;

	/* The counts, held to their fields as FreeBSD's are. */
	info->tcpi_snd_rexmitpack = (uint32_t)counters->retransmit_segments;
	info->tcpi_rcv_ooopack = (uint32_t)counters->out_of_order_in;
	info->tcpi_snd_zerowin = (uint32_t)counters->zero_windows_out;
	info->tcpi_total_tlp = (uint32_t)counters->tlp_probes;
	info->tcpi_total_tlp_bytes = counters->tlp_bytes;

	/* What the receive side holds past a gap, and the duplicates in a row. */
	info->tcpi_rcv_numsacks = tcp_info_sack_blocks_locked(endpoint);
	info->tcpi_dupacks = tcp->duplicate_acks;
}

/*
 * The completion of a segment a device held (packet-buf.h, tx_done): gives
 * its bytes back to the connection and wakes the network worker when new
 * data waited for them, or when the last byte of a closed connection came
 * back.  It runs in the driver's context, perhaps an interrupt's, and does
 * not touch the connection after its one atomic step, from which the
 * worker may free it.
 *
 * Procedure referenced: Linux 7.2 net/ipv4/tcp_output.c (tcp_wfree: the
 * bytes given back, then the socket queued for its sending once it was
 * throttled; the socket freed only with the last of them).
 */
static void
tcp_tsq_done(
	void *owner,
	unsigned bytes)
{
	struct tcp_endpoint *endpoint;
	unsigned state;
	unsigned next;
	unsigned taken;
	int exchanged;

	/* Takes the bytes and the throttle in one step. */
	endpoint = owner;
	state = atomic_load_acquire(&endpoint->tcp.tsq_state);
	for (;;) {
		taken = bytes;
		if (taken > (state & TCP_TSQ_BYTES))
			taken = state & TCP_TSQ_BYTES;

		/* Leaves the bytes that remain, with the throttle cleared. */
		next = (state - taken) & ~TCP_TSQ_THROTTLED;
		exchanged = atomic_compare_exchange(&endpoint->tcp.tsq_state, &state, next);
		if (exchanged)
			break;
	}

	/* The worker sends what waited, or frees the closed connection. */
	if ((state & TCP_TSQ_THROTTLED) != 0 ||
	    ((state & TCP_TSQ_DEAD) != 0 && (next & TCP_TSQ_BYTES) == 0))
		net_worker_wakeup();
}

/*
 * Gives the mode of TCP Small Queues the boot command line chooses: off
 * with TCP_TSQ_OFF_TOKEN (which wins), on otherwise, also with
 * TCP_TSQ_TOKEN and without a command line.
 */
static int
tcp_tsq_mode_of(
	const char *line)
{
	/* On without a command line. */
	if (line == NULL)
		return TCP_TSQ_MODE_ON;

	/* The off token wins. */
	if (kern_boot_parameters_token_present(line, TCP_TSQ_OFF_TOKEN) != 0)
		return TCP_TSQ_MODE_OFF;

	/* Otherwise on, with TCP_TSQ_TOKEN too, which only says what the default does. */
	return TCP_TSQ_MODE_ON;
}

/*
 * Tells whether a data segment through a device is counted against its
 * connection (TCP Small Queues): not with the off mode, only through a
 * device that gives its packets back, and only with payload.
 */
static int
tcp_tsq_counts(
	const struct net_device *device,
	size_t payload)
{
	/* Off with the off token. */
	if (tcp_tsq_mode == TCP_TSQ_MODE_OFF)
		return 0;

	/* Only through a device that gives its packets back. */
	if (device == NULL)
		return 0;

	/* The device must give back packets it has sent. */
	if ((device->capabilities & NET_DEVICE_CAP_TX_DONE) == 0)
		return 0;

	/* Only data. */
	if (payload == 0)
		return 0;

	/* Counted. */
	return 1;
}

/*
 * The shift of the pacing rate that gives what a connection may keep queued in a device
 * (TCP Small Queues): a wireless device aggregates frames and gives them back late, so it
 * takes four times the share of a wired one.
 */
static unsigned
tcp_tsq_rate_shift(
	const struct net_device *device)
{
	/* A wireless device keeps four times as much. */
	if (device != NULL && (device->capabilities & NET_DEVICE_CAP_WLAN) != 0)
		return TCP_TSQ_RATE_SHIFT_WLAN;

	/* Any other: about a millisecond. */
	return TCP_TSQ_RATE_SHIFT;
}

/*
 * Counts a data segment handed to a device that reports its completions
 * against the connection (TCP Small Queues), with a reference the caller
 * keeps across the hand-over and gives to tcp_tsq_settle.  0, nothing
 * counted, without the boot token, for a device without completions, for a
 * segment without payload, or for a packet counted already (a copy still in
 * a device).
 */
static int
tcp_tsq_charge(
	struct tcp_endpoint *endpoint,
	const struct net_device *device,
	struct packet_buf *packet,
	size_t payload)
{
	unsigned bytes;
	unsigned held;
	unsigned shift;
	int counts;

	/* Only with the boot token, and only data through a device that gives its packets back. */
	counts = tcp_tsq_counts(device, payload);
	if (!counts)
		return 0;

	/* Notes the device's share for the limit; written only when it changes. */
	shift = tcp_tsq_rate_shift(device);
	if (atomic_raw_load_relaxed(&endpoint->tcp.tsq_rate_shift) != shift)
		atomic_raw_store_relaxed(&endpoint->tcp.tsq_rate_shift, shift);

	/* A packet counted already is not counted twice. */
	held = atomic_load_acquire(&packet->tx_bytes);
	if (held != 0)
		return 0;

	/* The connection's count first, then the packet's completion, published by its bytes. */
	bytes = (unsigned)packet_buf_total_length(packet);
	(void)atomic_fetch_add_relaxed(&endpoint->tcp.tsq_state, bytes);
	packet->tx_done = tcp_tsq_done;
	packet->tx_owner = endpoint;
	atomic_store_release(&packet->tx_bytes, bytes);

	/* Keeps the packet, so that a refusal can still give its bytes back. */
	packet_buf_ref(packet);

	/* Succeeded: counted. */
	return 1;
}

/*
 * The shift of what the devices held of a connection when one refused
 * its segment, which gives what the connection is bounded to: a
 * connection through a wireless device (its tsq_rate_shift is the
 * wireless one) keeps TCP_TSQ_CEILING_SHIFT_WLAN's share, any other
 * TCP_TSQ_CEILING_SHIFT's.
 */
static unsigned
tcp_tsq_ceiling_shift(
	const struct tcp_endpoint *endpoint)
{
	/* A connection through a wireless device keeps more of its queue. */
	if (atomic_raw_load_relaxed(&endpoint->tcp.tsq_rate_shift) == TCP_TSQ_RATE_SHIFT_WLAN)
		return TCP_TSQ_CEILING_SHIFT_WLAN;

	/* Any other: half. */
	return TCP_TSQ_CEILING_SHIFT;
}

/*
 * Bounds the connection by the device after a device that reports its
 * completions refused one of its data segments for a full queue
 * (TCP_TSQ_CEILING_SHIFT), taking the socket lock.  What the devices hold
 * of the connection then is about the share of the queue it can have;
 * with nothing held, the queue was full of others' frames, and the bound
 * stays as it was.
 */
static void
tcp_tsq_device_full(
	struct tcp_endpoint *endpoint)
{
	unsigned long irq;
	unsigned state;
	uint32_t held;

	/* The bound is read under the socket lock, which nests inside the output lock the caller holds. */
	irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

	/* Most of what the devices hold of it (half, or seven eighths through a wireless device), from now. */
	state = atomic_load_acquire(&endpoint->tcp.tsq_state);
	held = state & TCP_TSQ_BYTES;
	if (held != 0) {
		endpoint->tcp.tsq_ceiling = held - (held >> tcp_tsq_ceiling_shift(endpoint));
		endpoint->tcp.tsq_ceiling_since = sched_ticks();
	}

	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);
}

/*
 * Ends the hand-over of a counted segment: one the way refused (the
 * device, the neighbour, the route) gives its bytes back now, as nothing
 * holds it any more or soon will not, and a device's full queue bounds
 * the connection by the device; then the reference goes.  The caller
 * holds no socket lock.
 */
static void
tcp_tsq_settle(
	struct tcp_endpoint *endpoint,
	struct packet_buf *packet,
	int error)
{
	enum tcp_refusal refusal;

	/* A refused segment's bytes come back now. */
	if (error != 0)
		packet_buf_tx_done(packet);

	/* A full device queue: what the device holds of the connection now bounds it. */
	refusal = tcp_refusal_of(error);
	if (refusal == TCP_REFUSAL_DEVICE)
		tcp_tsq_device_full(endpoint);

	/* The reference tcp_tsq_charge took. */
	packet_buf_free(packet);
}

/*
 * Gives the connection's bound by the device (tcp_tsq_device_full) as it
 * has grown since it was set, a segment for each smoothed round trip,
 * under the socket lock; 0 while there is none or it has grown past
 * TCP_TSQ_LIMIT_MAX, where it bounds nothing.
 */
static uint32_t
tcp_tsq_ceiling_locked(
	const struct tcp_endpoint *endpoint)
{
	uint64_t elapsed;
	uint64_t grown;
	uint64_t ceiling;

	/* No device has refused the connection. */
	if (endpoint->tcp.tsq_ceiling == 0)
		return 0;

	/* A segment for each round trip since, once a round trip was measured. */
	grown = 0;
	if (endpoint->tcp.srtt_us != 0) {
		elapsed = kern_ticks_to_us(sched_ticks() - endpoint->tcp.tsq_ceiling_since);
		grown = elapsed / endpoint->tcp.srtt_us;
		if (grown >= TCP_TSQ_LIMIT_MAX)
			return 0;

		/* Turns the elapsed round trips into bytes. */
		grown *= tcp_segment_size_locked(endpoint);
	}

	/* Grown past the cap, it bounds nothing any more. */
	ceiling = endpoint->tcp.tsq_ceiling + grown;
	if (ceiling >= TCP_TSQ_LIMIT_MAX)
		return 0;

	/* Succeeded: the bound. */
	return (uint32_t)ceiling;
}

/*
 * Gives the most bytes the connection may keep in its devices now, under
 * the socket lock: TCP_TSQ_RATE_SHIFT's share of a second at its pacing
 * rate (TCP_TSQ_RATE_SHIFT_WLAN's through a wireless device), between TCP_TSQ_SEGMENTS_MIN segments and TCP_TSQ_LIMIT_MAX, the
 * cap while there is no rate yet, and twice that for a resend.  The rate
 * is BBR's own, or the window (or the flight, when larger) over the
 * smoothed round trip at the ratio of slow start or after it, whether
 * pacing is on or not.  The connection's bound by the device, when a
 * device refused it, is the most, though never under the floor.
 *
 * Procedure referenced: Linux 7.2 net/ipv4/tcp_output.c
 * (tcp_small_queue_check) and net/ipv4/tcp_input.c
 * (tcp_update_pacing_rate).
 */
static uint32_t
tcp_tsq_limit_locked(
	const struct tcp_endpoint *endpoint,
	int resend)
{
	uint64_t rate;
	uint64_t window;
	uint64_t flight;
	uint64_t limit;
	uint32_t floor;
	uint32_t ceiling;
	unsigned ratio;
	unsigned shift;

	/* The device's share of the rate, a wired one's before any segment was counted. */
	shift = atomic_raw_load_relaxed(&endpoint->tcp.tsq_rate_shift);
	if (shift == 0)
		shift = TCP_TSQ_RATE_SHIFT;

	/* The rate: BBR's, or the window's over the round trip once one was measured. */
	rate = 0;
	if (endpoint->tcp.cc == TCP_CC_BBR) {
		rate = endpoint->tcp.bbr.pacing_rate;
	} else if (endpoint->tcp.rtt_samples != 0 && endpoint->tcp.srtt_us != 0) {
		window = endpoint->tcp.cwnd;
		flight = tcp_sent_end_locked(endpoint) - endpoint->tcp.send_unacknowledged;
		if (flight > window)
			window = flight;

		/* Chooses the ratio for the phase of the congestion window. */
		ratio = TCP_TSQ_RATIO_AVOIDANCE;
		if (endpoint->tcp.cwnd < endpoint->tcp.ssthresh / 2U)
			ratio = TCP_TSQ_RATIO_SLOW_START;

		/* The rate that window and ratio give. */
		rate = window * ratio * 10000U / endpoint->tcp.srtt_us;
	}

	/* About a millisecond at the rate, within the floor and the cap; without a rate, the cap. */
	floor = TCP_TSQ_SEGMENTS_MIN * tcp_segment_size_locked(endpoint);
	limit = TCP_TSQ_LIMIT_MAX;
	if (rate != 0) {
		limit = rate >> shift;
		if (limit < floor)
			limit = floor;

		/* No more than the cap. */
		if (limit > TCP_TSQ_LIMIT_MAX)
			limit = TCP_TSQ_LIMIT_MAX;
	}

	/* A resend may keep twice as much. */
	if (resend)
		limit <<= TCP_TSQ_RESEND_SHIFT;

	/* The device's own room, as it is, though never under the floor. */
	ceiling = tcp_tsq_ceiling_locked(endpoint);
	if (ceiling != 0 && limit > ceiling) {
		limit = ceiling;
		if (limit < floor)
			limit = floor;
	}

	/* Succeeded: the limit. */
	return (uint32_t)limit;
}

/*
 * Tells whether TCP Small Queues holds the next new data, or a resend
 * (of an entry made unsent again, or of a hole), back, under the socket
 * lock: the devices
 * hold more of the connection than its limit, and more than one entry is
 * in flight (with one at most, no acknowledgement may come to send it,
 * so it goes).  Holding it marks the connection throttled in the same
 * atomic step that reads the count, so a completion that gives bytes back
 * after it wakes the worker.
 *
 * Procedure referenced: Linux 7.2 net/ipv4/tcp_output.c
 * (tcp_small_queue_check, TSQ_THROTTLED; tcp_xmit_retransmit_queue for
 * resends).
 */
static int
tcp_tsq_holds_locked(
	struct tcp_endpoint *endpoint,
	int resend)
{
	unsigned state;
	unsigned sent;
	uint32_t limit;
	int exchanged;

	/* At most one entry in flight: it goes. */
	sent = tcp_sent_count_locked(endpoint);
	if (sent <= 1U)
		return 0;

	/* Nothing in a device: it goes. */
	state = atomic_load_acquire(&endpoint->tcp.tsq_state);
	if ((state & TCP_TSQ_BYTES) == 0)
		return 0;

	/* Within the limit it goes; past it the connection is marked throttled. */
	limit = tcp_tsq_limit_locked(endpoint, resend);
	for (;;) {
		if ((state & TCP_TSQ_BYTES) <= limit)
			return 0;

		/* Another sender already throttled the connection. */
		if ((state & TCP_TSQ_THROTTLED) != 0)
			return 1;

		/* Marks the connection throttled, reading the state again if it changed. */
		exchanged = atomic_compare_exchange(&endpoint->tcp.tsq_state, &state, state | TCP_TSQ_THROTTLED);
		if (exchanged)
			return 1;
	}
}

/*
 * Has the output retry send the new data TCP Small Queues held back, under
 * the socket lock: on the network worker's pass a completion wakes, and
 * after TCP_SEND_RETRY_MS at the latest, should no completion come.
 */
static void
tcp_tsq_hold_locked(
	struct tcp_endpoint *endpoint,
	uint64_t now)
{
	uint64_t deadline;

	/* The next pass, and the latest. */
	endpoint->tcp.output_retry_on_pass = 1;
	deadline = now + kern_ms_to_ticks(TCP_SEND_RETRY_MS);
	if (endpoint->tcp.output_retry_deadline == 0 || deadline < endpoint->tcp.output_retry_deadline)
		endpoint->tcp.output_retry_deadline = deadline;
}

/*
 * Frees a closed connection's memory, or, while a device still holds some
 * of its segments, leaves it to the network worker, which frees it once
 * the last byte came back (tcp_tsq_reap).  The caller has released
 * everything else the connection held.
 */
static void
tcp_tsq_free(
	struct tcp_endpoint *endpoint)
{
	unsigned long irq;
	unsigned state;

	/* No byte in a device: freed now.  Nothing adds bytes to a closed connection. */
	state = atomic_load_acquire(&endpoint->tcp.tsq_state);
	if ((state & TCP_TSQ_BYTES) == 0) {
		kern_free(endpoint);
		return;
	}

	/*
	 * Left to the worker, which the completion of the last byte wakes:
	 * marked first, as once it is on the list the worker may free it.
	 */
	(void)atomic_raw_fetch_or_release(&endpoint->tcp.tsq_state.value, TCP_TSQ_DEAD);
	irq = spin_lock_irqsave(&tcp_registry_lock);

	endpoint->next = tcp_tsq_dead;
	tcp_tsq_dead = endpoint;

	spin_unlock_irqrestore(&tcp_registry_lock, irq);

	/* The last byte may have come back before it was on the list: the worker looks once anyway. */
	net_worker_wakeup();
}

/*
 * Frees the closed connections whose devices gave every byte back; the
 * network worker calls it on each pass.
 */
static void
tcp_tsq_reap(
	void)
{
	struct tcp_endpoint *endpoint;
	struct tcp_endpoint **link;
	struct tcp_endpoint *freed;
	unsigned long irq;
	unsigned state;

	/* Unlinks those with nothing left, under the registry lock. */
	freed = NULL;
	irq = spin_lock_irqsave(&tcp_registry_lock);

	link = &tcp_tsq_dead;
	while (*link != NULL) {
		endpoint = *link;
		state = atomic_load_acquire(&endpoint->tcp.tsq_state);
		if ((state & TCP_TSQ_BYTES) != 0) {
			link = &endpoint->next;
			continue;
		}

		/* Moves an endpoint with nothing left onto the list to free. */
		*link = endpoint->next;
		endpoint->next = freed;
		freed = endpoint;
	}

	spin_unlock_irqrestore(&tcp_registry_lock, irq);

	/* Frees them outside the lock. */
	while (freed != NULL) {
		endpoint = freed;
		freed = endpoint->next;
		kern_free(endpoint);
	}
}

/*
 * Builds and transmits one segment with an explicit sequence number, in
 * turn with the connection's other segments.
 *
 * The connection's output lock is held from the header's first byte to
 * the device's acceptance, so the device takes the segments in the order
 * they were built, whichever thread builds each.  The caller holds no
 * socket lock.
 */
static int
tcp_output_segment(
	struct tcp_endpoint *endpoint,
	uint32_t sequence,
	uint8_t flags,
	const void *data,
	size_t length,
	struct packet_buf *carrier,
	unsigned output)
{
	int error;

	/* Builds the segment and hands it to the device while no other segment of the connection can pass it. */
	mutex_lock(&endpoint->tcp.output_lock);

	error = tcp_output_segment_owned(endpoint, sequence, flags, data, length, carrier, output);

	mutex_unlock(&endpoint->tcp.output_lock);

	/* Reports why the segment did not go. */
	if (error != 0)
		return error;

	/* Succeeded: the device has the segment. */
	return 0;
}

/* Builds and transmits one segment, the caller holding the connection's output lock. */
static int
tcp_output_segment_owned(
	struct tcp_endpoint *endpoint,
	uint32_t sequence,
	uint8_t flags,
	const void *data,
	size_t length,
	struct packet_buf *carrier,
	unsigned output)
{
	struct net_device *device;
	struct packet_buf *packet;
	struct tcp_wire *tcp;
	uint32_t acknowledgement;
	struct in6_addr source6;
	struct ipv6_way way6;
	unsigned long generation;
	uint32_t next_hop;
	uint32_t source;
	int routed;
	uint16_t checksum;
	uint32_t window;
	uint32_t offered;
	uint32_t step;
	uint16_t field;
	unsigned shift;
	uint16_t mss;
	uint8_t *option;
	size_t options;
	uint32_t sack_blocks[TCP_SACK_BLOCKS_MAX][2];
	uint32_t sack_acknowledgement;
	unsigned sack_limit;
	unsigned sack_count;
	unsigned index;
	size_t at;
	void *payload;
	int timestamps;
	int ipv6;
	int error;
	int pure;
	int ae;
	int accecn_option;
	uint8_t ecn_flags;
	uint32_t accecn_e0b;
	uint32_t accecn_e1b;
	uint32_t accecn_ceb;
	uint32_t sent_e0b;
	uint32_t sent_e1b;
	uint32_t sent_ceb;
	size_t fastopen;
	size_t pad;
	unsigned needed;
	int tso;
	int charged;
#if CONFIG_TCP_TEST_LOSS
	int dropped;
#endif

	/*
	 * The timestamps option (RFC 7323 section 3.2): in a SYN that offers
	 * it, and once both ends offered it in every segment but a reset.
	 */
	timestamps = 0;
	if ((flags & TCP_SYN) != 0)
		timestamps = endpoint->tcp.ts_offered != 0;
	else if ((flags & TCP_RST) == 0)
		timestamps = endpoint->tcp.ts_on != 0;

	/*
	 * A SYN carries the maximum segment size this end takes: what the
	 * route's interface carries (tcp_path_mss), which the receive window
	 * counts in; without the option a peer assumes its own size.
	 */
	options = 0;
	if (timestamps)
		options = TCP_TIMESTAMP_BYTES;

	/* A SYN carries the MSS option. */
	if ((flags & TCP_SYN) != 0)
		options += 4U;

	/* A SYN offers SACK. */
	if ((flags & TCP_SYN) != 0 && endpoint->tcp.sack_offered != 0)
		options += 4U;
	if ((flags & TCP_SYN) != 0 && endpoint->tcp.wscale_offered != 0)
		options += 4U;

	/*
	 * Fast Open's option (RFC 7413 section 4.1.1) on a first SYN or
	 * SYN-ACK, never a resent one (section 4.2.1): a client's cookie or
	 * request, a server's child's cookie for the client, after NOPs that
	 * bring it to a word.  It goes only where it fits beside the others.
	 */
	fastopen = 0;
	if ((flags & TCP_SYN) != 0 && endpoint->tcp.tfo_option != 0 && endpoint->tcp.syn_timed_out == 0) {
		fastopen = (2U + endpoint->tcp.tfo_cookie_length + 3U) & ~(size_t)3U;
		if (options + fastopen > TCP_OPTIONS_MAX)
			fastopen = 0;

		/* Counts the Fast Open option. */
		options += fastopen;
	}

	/*
	 * A segment without data that acknowledges (not a SYN or a reset)
	 * reports the segments kept ahead of a gap and a duplicate's range
	 * (RFC 2018, RFC 2883): two NOPs, then kind 5 with a length of 2 and
	 * eight bytes a block, three blocks at most beside the timestamps.
	 * One with data carries none: its payload is a full segment, which
	 * the options would push past the MTU.
	 */
	sack_count = 0;
	sack_acknowledgement = 0;
	sack_limit = TCP_SACK_BLOCKS_MAX;
	if (timestamps)
		sack_limit = TCP_SACK_BLOCKS_MAX_TIMESTAMPS;

	/* Only a pure acknowledgement carries SACK blocks. */
	if ((flags & (TCP_SYN | TCP_RST)) == 0 &&
	    (flags & TCP_ACK) != 0 &&
	    length == 0 &&
	    carrier == NULL &&
	    endpoint->tcp.sack_on != 0)
		sack_count = tcp_sack_blocks(endpoint, sack_blocks, sack_limit, &sack_acknowledgement);

	/* Makes room for the option the blocks make. */
	if (sack_count != 0)
		options += 4U + 8U * sack_count;

	/*
	 * ECN's flags (RFC 3168 section 6.1, RFC 9768 sections 3.1 and 3.2):
	 * a SYN's request or a SYN-ACK's answer, ECE, or the ACE counter, read
	 * without the socket lock as the acknowledgement is.  A pure
	 * acknowledgement has no data and no SACK blocks.
	 */
	pure = 0;
	if ((flags & (TCP_SYN | TCP_RST)) == 0 && length == 0 && carrier == NULL && sack_count == 0)
		pure = 1;

	/* Asks for the ECN flags this segment takes. */
	ae = 0;
	ecn_flags = tcp_ecn_output_flags(endpoint, flags, pure, &ae);
	flags = (uint8_t)((flags & ~(TCP_ECE | TCP_CWR)) | ecn_flags);

	/*
	 * The Accurate ECN option (RFC 9768 section 3.2.3.3), whole, when it
	 * fits beside the others: on a first SYN-ACK of Accurate ECN, which
	 * tests the path, and on a pure acknowledgement when a byte counter
	 * moved since the last one went, or on the client's acknowledgement
	 * of the SYN-ACK.  It gives way to SACK blocks.
	 */
	accecn_option = 0;
	accecn_e0b = 0;
	accecn_e1b = 0;
	accecn_ceb = 0;
	sent_e0b = 0;
	sent_e1b = 0;
	sent_ceb = 0;
	if (endpoint->tcp.ecn_on == TCP_ECN_STATE_ACCURATE && (flags & TCP_RST) == 0) {
		accecn_e0b = atomic_load_acquire(&endpoint->tcp.ecn_r_e0b);
		accecn_e1b = atomic_load_acquire(&endpoint->tcp.ecn_r_e1b);
		accecn_ceb = atomic_load_acquire(&endpoint->tcp.ecn_r_ceb);
		sent_e0b = atomic_load_acquire(&endpoint->tcp.ecn_option_sent_e0b);
		sent_e1b = atomic_load_acquire(&endpoint->tcp.ecn_option_sent_e1b);
		sent_ceb = atomic_load_acquire(&endpoint->tcp.ecn_option_sent_ceb);
		if ((flags & (TCP_SYN | TCP_ACK)) == (TCP_SYN | TCP_ACK)) {
			if (endpoint->tcp.syn_timed_out == 0)
				accecn_option = 1;
		} else if (pure) {
			if (endpoint->tcp.ecn_handshake_ace != 0 ||
			    accecn_e0b != sent_e0b ||
			    accecn_e1b != sent_e1b ||
			    accecn_ceb != sent_ceb)
				accecn_option = 1;
		}
	}

	/* Makes room for it. */
	if (accecn_option)
		options += TCP_ACCECN_OPTION_BYTES;

	/* Routes the segment: over IPv6 to an IPv6 peer, else over IPv4. */
	source = 0;
	mss = 0;
	ipv6 = inet_socket_speaks_ipv6(&endpoint->tcp.inet);
	routed = 0;
	next_hop = 0;
	if (ipv6) {
		/*
		 * The way the connection's last lookup found, while nothing has
		 * changed since; else a lookup, kept for the segments after.
		 */
		routed = tcp6_route_cached(endpoint, &device, &source6, &way6);
		error = 0;
		if (!routed) {
			generation = route_generation();
			error = tcp6_route(endpoint, &device, &source6);
			if (error == 0)
				tcp6_route_remember(endpoint, device, generation);
		}
	} else {
		/*
		 * The way the connection's last lookup found, while nothing has
		 * changed since; else a lookup, kept for the segments after.
		 */
		routed = tcp_route_cached(endpoint, &device, &source, &next_hop);
		error = 0;
		if (!routed) {
			generation = route_generation();
			error = tcp_route(endpoint, &device, &source);
			if (error == 0)
				tcp_route_remember(endpoint, device, source, generation);
		}
	}

	/* Gives the carrier back when no route could be found. */
	if (error != 0) {
		packet_buf_free(carrier);
		return error;
	}

	/*
	 * A TSO packet goes only by the way kept for IPv4 segments, through a
	 * device that cuts it into no more segments than it takes; otherwise
	 * EOPNOTSUPP has the caller send its entries one by one.
	 */
	tso = carrier != NULL && (carrier->flags & PACKET_BUF_TX_TSO) != 0;
	if (tso) {
		needed = NET_DEVICE_CAP_SG | NET_DEVICE_CAP_TSO4 | NET_DEVICE_CAP_TX_CSUM_IPV4_TCP;
		if (ipv6 || !routed || device == NULL || (device->capabilities & needed) != needed ||
		    carrier->frag_count > device->tso_max_segments) {
			packet_buf_free(carrier);
			if (device != NULL)
				net_device_release(device);

			/* Reports that this device cannot carry the packet. */
			return EOPNOTSUPP;
		}
	}

	/* The size a SYN offers, which the connection's receive window then counts in. */
	if ((flags & TCP_SYN) != 0) {
		mss = (uint16_t)tcp_path_mss(endpoint, device, ipv6);
		endpoint->tcp.receive_mss = mss;
	}

	/*
	 * A carrier holds the payload already: the header goes in front of
	 * it, into the headroom its copy was made with.
	 */
	if (carrier != NULL) {
		packet = carrier;
		tcp = packet_buf_push(packet, sizeof(*tcp) + options);
		if (tcp == NULL) {
			packet_buf_free(packet);
			if (device != NULL)
				net_device_release(device);
			return EMSGSIZE;
		}
	} else {
		/*
		 * Allocates its buffer.  An empty pool is ENOMEM, which tells it
		 * from a full device queue (ENOBUFS from the driver): the device
		 * says when it has room again, the pool does not.
		 */
		packet = packet_buf_alloc_for(PACKET_BUF_DEFAULT_HEADROOM,
		    sizeof(*tcp) + options + length, 0, &error);
		if (packet == NULL) {
			if (device != NULL)
				net_device_release(device);

			/* An empty pool is reported as out of memory. */
			if (error == ENOBUFS)
				return ENOMEM;
			return error;
		}

		/* A segment too large for one packet's storage is never sent (the callers keep within TCP_SEGMENT_MAX_JUMBO). */
		tcp = packet_buf_append(packet, sizeof(*tcp) + options);
		payload = packet_buf_append(packet, length);
		if (tcp == NULL || payload == NULL) {
			packet_buf_free(packet);
			if (device != NULL)
				net_device_release(device);
			return EMSGSIZE;
		}

		/* The payload. */
		if (length != 0)
			kern_memcpy(payload, data, length);
	}

	/* Fills the header with the current receive state and the free space. */
	kern_memset(tcp, 0, sizeof(*tcp));
	wire_put16(tcp->source, endpoint->tcp.inet.local_port);
	wire_put16(tcp->destination, endpoint->tcp.inet.remote_port);
	wire_put32(tcp->sequence, sequence);
	tcp->data_offset = (uint8_t)((5U + options / 4U) << 4);
	if (ae)
		tcp->data_offset |= TCP_AE_BIT;

	/* Sets the flag bits the ECN rules gave. */
	tcp->flags = flags;

	/*
	 * The timestamps first: this end's clock (TSval) and the peer's
	 * TS.Recent echoed (TSecr), read without the socket lock as the
	 * acknowledgement is; a SYN that opens a connection echoes nothing.
	 */
	option = (uint8_t *)(tcp + 1);
	at = 0;
	if (timestamps) {
		option[0] = TCP_OPTION_NOP;
		option[1] = TCP_OPTION_NOP;
		option[2] = TCP_OPTION_TIMESTAMP;
		option[3] = TCP_TIMESTAMP_LENGTH;
		wire_put32(option + 4U, tcp_timestamp_stamp(endpoint));
		wire_put32(option + 8U, endpoint->tcp.ts_recent);
		at = TCP_TIMESTAMP_BYTES;
	}

	/*
	 * A SYN's options after them: the MSS (kind 2, length 4),
	 * SACK-Permitted (two NOPs, kind 4, length 2) and the window scale (a
	 * NOP, kind 3, length 3, this end's shift), each offered.
	 */
	if ((flags & TCP_SYN) != 0) {
		option[at] = TCP_OPTION_MSS;
		option[at + 1U] = 4U;
		option[at + 2U] = (uint8_t)(mss >> 8);
		option[at + 3U] = (uint8_t)(mss & 0xffU);
		at += 4U;

		/* Then SACK-Permitted when this end offers selective acknowledgements. */
		if (endpoint->tcp.sack_offered != 0) {
			option[at] = TCP_OPTION_NOP;
			option[at + 1U] = TCP_OPTION_NOP;
			option[at + 2U] = TCP_OPTION_SACK_PERMITTED;
			option[at + 3U] = 2U;
			at += 4U;
		}

		/* Then the window scale. */
		if (endpoint->tcp.wscale_offered != 0) {
			option[at] = TCP_OPTION_NOP;
			option[at + 1U] = TCP_OPTION_WSCALE;
			option[at + 2U] = 3U;
			option[at + 3U] = endpoint->tcp.receive_wscale;
			at += 4U;
		}

		/* Then Fast Open's: the NOPs in front, kind 34, its length, and the cookie (none in a request). */
		if (fastopen != 0) {
			pad = fastopen - (2U + endpoint->tcp.tfo_cookie_length);
			for (index = 0; index < pad; index++)
				option[at + index] = TCP_OPTION_NOP;

			/* Writes the option itself: kind, length and cookie. */
			option[at + pad] = TCP_OPTION_FASTOPEN;
			option[at + pad + 1U] = (uint8_t)(2U + endpoint->tcp.tfo_cookie_length);
			kern_memcpy(&option[at + pad + 2U], endpoint->tcp.tfo_cookie, endpoint->tcp.tfo_cookie_length);
			at += fastopen;
		}
	}

	/* The Accurate ECN option, order 0, after a NOP: EE0B, ECEB and EE1B, the counters' low 24 bits. */
	if (accecn_option) {
		option[at] = TCP_OPTION_NOP;
		option[at + 1U] = TCP_OPTION_ACCECN0;
		option[at + 2U] = TCP_ACCECN_OPTION_LENGTH;
		option[at + 3U] = (uint8_t)((accecn_e0b >> 16) & 0xffU);
		option[at + 4U] = (uint8_t)((accecn_e0b >> 8) & 0xffU);
		option[at + 5U] = (uint8_t)(accecn_e0b & 0xffU);
		option[at + 6U] = (uint8_t)((accecn_ceb >> 16) & 0xffU);
		option[at + 7U] = (uint8_t)((accecn_ceb >> 8) & 0xffU);
		option[at + 8U] = (uint8_t)(accecn_ceb & 0xffU);
		option[at + 9U] = (uint8_t)((accecn_e1b >> 16) & 0xffU);
		option[at + 10U] = (uint8_t)((accecn_e1b >> 8) & 0xffU);
		option[at + 11U] = (uint8_t)(accecn_e1b & 0xffU);
		at += TCP_ACCECN_OPTION_BYTES;

		/* What it said, which the next pure acknowledgement compares with. */
		atomic_store_release(&endpoint->tcp.ecn_option_sent_e0b, accecn_e0b);
		atomic_store_release(&endpoint->tcp.ecn_option_sent_e1b, accecn_e1b);
		atomic_store_release(&endpoint->tcp.ecn_option_sent_ceb, accecn_ceb);
	}

	/* An acknowledgement's SACK blocks after the timestamps, each its left and right edge. */
	if (sack_count != 0) {
		option[at] = TCP_OPTION_NOP;
		option[at + 1U] = TCP_OPTION_NOP;
		option[at + 2U] = TCP_OPTION_SACK;
		option[at + 3U] = (uint8_t)(2U + 8U * sack_count);

		/* Writes each block's left edge and the sequence after its right edge. */
		for (index = 0; index < sack_count; index++) {
			wire_put32(option + at + 4U + 8U * index, sack_blocks[index][0]);
			wire_put32(option + at + 8U + 8U * index, sack_blocks[index][1]);
		}
	}

	/*
	 * The acknowledgement, read once for its field and the edge, without
	 * the socket lock: receive_next moves with the receive queue under that
	 * lock (socket_enqueue_stream_advance), and taking the lock for every
	 * segment slowed the receive path.  What it would spare is rare: an
	 * acknowledgement a moment old with the window already narrowed.
	 */
	acknowledgement = endpoint->tcp.receive_next;

	/* One with SACK blocks acknowledges what they were made against (they lie above it). */
	if (sack_count != 0)
		acknowledgement = sack_acknowledgement;

	/*
	 * The window: scaled by this end's shift once both ends scale, never
	 * in a SYN (RFC 7323 section 2.2), and rounded down to what the field
	 * says.  The bytes it says are what the peer was promised.
	 */
	window = tcp_receive_window(endpoint);

	/*
	 * The receiver's silly window avoidance (RFC 9293 section 3.8.6.2.2):
	 * the right edge offered moves on only by min(half the buffer, a
	 * segment) or more; a smaller opening keeps the edge offered before.
	 * The window is never more than the room, so a smaller room than
	 * that edge is what is offered.
	 */
	if ((flags & TCP_SYN) == 0 && endpoint->tcp.receive_edge_set != 0) {
		offered = tcp_receive_offered(endpoint);
		step = tcp_receive_sws_step(endpoint);
		if (window > offered && window - offered < step)
			window = offered;
	}

	/* The shift the window is scaled by: none in a SYN or without scaling. */
	shift = 0;
	if (endpoint->tcp.wscale_on != 0 && (flags & TCP_SYN) == 0)
		shift = endpoint->tcp.receive_wscale;
	if ((window >> shift) > 0xffffU)
		window = 0xffffU << shift;
	field = (uint16_t)(window >> shift);

	/*
	 * A window update that would repeat the last segment's acknowledgement
	 * and window does not go: an acknowledgement sent meanwhile told the
	 * peer of the room already, and the same one again is a duplicate
	 * acknowledgement to it, which its fast retransmit counts.
	 */
	if ((output & TCP_OUTPUT_NEWS_ONLY) != 0 && sack_count == 0 && endpoint->tcp.receive_edge_set != 0 &&
	    acknowledgement + endpoint->tcp.advertised_window == endpoint->tcp.receive_edge &&
	    ((uint32_t)field << shift) == endpoint->tcp.advertised_window) {
		packet_buf_free(packet);
		if (device != NULL)
			net_device_release(device);
		return EALREADY;
	}

	/* What the peer is now told: the window and its right edge. */
	endpoint->tcp.advertised_window = (uint32_t)field << shift;
	endpoint->tcp.receive_edge = acknowledgement + endpoint->tcp.advertised_window;
	endpoint->tcp.receive_edge_set = 1;

	/* Both in their fields. */
	wire_put32(tcp->acknowledgement, acknowledgement);
	wire_put16(tcp->window, field);

#if CONFIG_TCP_TEST_LOSS
	/* A test kernel loses the data segments its loss rule names, as the wire would: they count as sent. */
	dropped = tcp_test_loss_out(endpoint, sequence, flags, packet->length - (sizeof(*tcp) + options));
	if (dropped) {
		packet_buf_free(packet);
		if (device != NULL)
			net_device_release(device);

		/* Succeeded: the test dropped the segment as the wire would. */
		return 0;
	}
#endif

	/* A copy sent before may carry the marks of its last way out. */
	packet->flags &= ~(PACKET_BUF_TX_CSUM_TCP | PACKET_BUF_TX_CSUM_IPV4 | PACKET_BUF_TX_RETRIED);

	/* One the output retry sends again after a refusal tells the device so. */
	if ((output & TCP_OUTPUT_RETRIED) != 0)
		packet->flags |= PACKET_BUF_TX_RETRIED;

	/* The Type of Service byte or traffic class the socket's packets go with (IP_TOS, IPV6_TCLASS). */
	packet->traffic_class = inet_socket_send_class(&endpoint->tcp.inet, ipv6);

	/*
	 * New data goes ECT(0) once the ends agreed ECN, unless the handshake
	 * said not to (RFC 3168 sections 6.1.1 and 6.1.5, RFC 9768 section
	 * 3.1.5); everything else goes Not-ECT.
	 */
	if ((output & TCP_OUTPUT_NEW_DATA) != 0 &&
	    endpoint->tcp.ecn_on != TCP_ECN_STATE_NONE &&
	    endpoint->tcp.ecn_ect != 0)
		packet->traffic_class |= PACKET_BUF_ECN_ECT0;

	/*
	 * A data segment through a device that gives its packets back counts
	 * against the connection's TCP Small Queues limit until it does.
	 */
	charged = tcp_tsq_charge(endpoint, device, packet,
	    packet_buf_total_length(packet) - (sizeof(*tcp) + options));

	/* Hands the segment to IPv6, with the checksum over its pseudo-header. */
	if (ipv6) {
		checksum = net_checksum_pseudo6(source6.s6_addr, endpoint->tcp.inet.remote6.s6_addr, IPPROTO_TCP,
		    packet->data, packet->length);
		wire_put16(tcp->checksum, checksum);
		if (routed) {
			error = ipv6_output_way(device, &source6, &endpoint->tcp.inet.remote6, &way6, IPPROTO_TCP,
			    packet);
		} else {
			error = ipv6_output(device, &source6, &endpoint->tcp.inet.remote6, IPPROTO_TCP, 0U, packet);
		}

		/* Settles the charge now that IPv6 has taken or refused the segment. */
		if (charged)
			tcp_tsq_settle(endpoint, packet, error);

		/* Gives back the device. */
		if (device != NULL)
			net_device_release(device);
		if (error != 0)
			return error;
		return 0;
	}

	/*
	 * Hands the segment to IPv4: with its checksum, or with the
	 * pseudo-header's partial sum for a device that completes it.
	 */
	if (tso) {
		/* A TSO packet's partial sum leaves the length out: the device adds each segment's. */
		checksum = net_checksum_pseudo_partial(source, endpoint->tcp.inet.remote_address, IPPROTO_TCP, 0);
		packet->flags |= PACKET_BUF_TX_CSUM_TCP;
		packet->l4_offset = (uint16_t)(packet->data - packet->storage);
	} else if (device != NULL && (device->capabilities & NET_DEVICE_CAP_TX_CSUM_IPV4_TCP) != 0) {
		checksum = net_checksum_pseudo_partial(source, endpoint->tcp.inet.remote_address,
		    IPPROTO_TCP, packet->length);
		packet->flags |= PACKET_BUF_TX_CSUM_TCP;
		packet->l4_offset = (uint16_t)(packet->data - packet->storage);
	} else {
		checksum = net_checksum_pseudo(source, endpoint->tcp.inet.remote_address,
		    IPPROTO_TCP, packet->data, packet->length);
	}

	/* The checksum, or the partial sum, in its field. */
	wire_put16(tcp->checksum, checksum);
	if (routed) {
		error = ipv4_output_routed(device, endpoint->tcp.inet.remote_address, next_hop,
		    IPPROTO_TCP, source, packet);
	} else {
		error = ipv4_output_sourced(device, endpoint->tcp.inet.remote_address,
		    IPPROTO_TCP, source, packet);
	}

	/* Settles the charge now that IPv4 has taken or refused the segment. */
	if (charged)
		tcp_tsq_settle(endpoint, packet, error);

	/* Gives back the device. */
	net_device_release(device);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Assigns a free ephemeral port under the registry lock. */
static int
tcp_allocate_port(
	struct tcp_endpoint *endpoint)
{
	unsigned long irq;
	int error;

	irq = spin_lock_irqsave(&tcp_registry_lock);

	error = tcp_allocate_port_locked(endpoint);

	spin_unlock_irqrestore(&tcp_registry_lock, irq);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Takes the retransmission record out of an endpoint for the caller to free.
 *
 * The unsent entries go with it, and so do the pending acknowledgements and
 * the output retry: a connection reset or given up owes the peer nothing, and
 * one just established has none yet.  send_flushing stays with the thread
 * that set it, which finds the ring emptied when it comes back.
 */
static void
tcp_retransmit_reset(
	struct tcp_endpoint *endpoint,
	struct tcp_discard *discard)
{
	unsigned index;
	unsigned slot;

	/* Hands every outstanding payload to the caller to free unlocked. */
	tcp_discard_init(discard);
	for (index = 0; index < endpoint->tcp.send_count; index++) {
		slot = tcp_send_slot(endpoint, index);
		tcp_discard_add(discard, endpoint->tcp.send_queue[slot].packet);
		endpoint->tcp.send_queue[slot].packet = NULL;
	}
	endpoint->tcp.send_first = 0;
	endpoint->tcp.send_count = 0;
	endpoint->tcp.send_unsent = 0;
	endpoint->tcp.send_owed = 0;
	endpoint->tcp.send_jumbo = 0;
	endpoint->tcp.send_bytes = 0;
	endpoint->tcp.send_small_outstanding = 0;
	endpoint->tcp.blackhole_resends = 0;
	endpoint->tcp.retransmit_deadline = 0;
	endpoint->tcp.retransmit_count = 0;
	endpoint->tcp.retransmit_since = 0;
	endpoint->tcp.retransmit_refused = 0;
	endpoint->tcp.retransmit_immediate = 0;
	endpoint->tcp.loss_deadline = 0;
	endpoint->tcp.loss_timer = TCP_LOSS_TIMER_NONE;
	endpoint->tcp.tlp_out = 0;
	endpoint->tcp.tlp_refused = 0;
	endpoint->tcp.limited_transmit = 0;
	endpoint->tcp.sacked_bytes = 0;
	endpoint->tcp.prr_on = 0;
	endpoint->tcp.undo_on = 0;
	endpoint->tcp.frto_state = 0;
	endpoint->tcp.frto_allow = 0;
	endpoint->tcp.eifel_state = TCP_EIFEL_NONE;
	endpoint->tcp.recovery = 0;
	endpoint->tcp.recovery_by_timeout = 0;
	endpoint->tcp.dupack_guard = 0;
	endpoint->tcp.duplicate_acks = 0;
	endpoint->tcp.persist = 0;
	endpoint->tcp.persist_shift = 0;
	endpoint->tcp.unack_since = 0;

	/* Nothing is owed the device any more. */
	endpoint->tcp.ack_pending = 0;
	tcp_output_retry_settle_locked(endpoint);
}

/* Empties a discard before the ring's copies are handed to it. */
static void
tcp_discard_init(
	struct tcp_discard *discard)
{
	discard->head = NULL;
	discard->count = 0;
}

/*
 * Hands a copy taken off the ring to a discard; the caller holds the
 * socket lock.
 *
 * Only threads that found the entry on the ring under the lock take a
 * reference to its copy (a send, a resend), so once it is off the ring the
 * count only falls.  While another holder has it (the device sending it,
 * whose queue may chain it through next), the ring's reference is dropped
 * here and that holder's free returns it to the pool.  Otherwise the
 * reference is the last, next is no one else's, and the copy is chained
 * for tcp_discard_free.
 */
static void
tcp_discard_add(
	struct tcp_discard *discard,
	struct packet_buf *packet)
{
	unsigned count;

	/* An entry without a copy counts, with nothing to free. */
	discard->count++;
	if (packet == NULL)
		return;

	/* Drops the ring's reference while another holder still has the copy. */
	count = refcount_put_not_last(&packet->refcount);
	if (count != 0)
		return;

	/* The last reference: what the other holders wrote before they let go is seen (acquire), and the copy is chained. */
	(void)refcount_load(&packet->refcount);
	packet->next = discard->head;
	discard->head = packet;
}

/* Frees the payloads a discard took, outside any lock. */
static void
tcp_discard_free(
	struct tcp_discard *discard)
{
	struct packet_buf *packet;

	/* Returns each chained copy to the pool, its next field cleared for the pool's next user. */
	while (discard->head != NULL) {
		packet = discard->head;
		discard->head = packet->next;
		packet->next = NULL;
		packet_buf_free(packet);
	}
	discard->count = 0;
}

/*
 * Tells whether one sequence number comes before another.
 *
 * Sequence numbers are compared modulo 2^32 (RFC 9293 section 3.4): left
 * comes first when it lies in the half of the space before right, which
 * stays true where the numbers wrap from 2^32 - 1 to 0.
 */
static int
tcp_sequence_before(
	uint32_t left,
	uint32_t right)
{
	int32_t distance;

	/* The signed distance from right to left: negative when left comes first. */
	distance = (int32_t)(left - right);

	/* left lies in the half of the space before right. */
	if (distance < 0)
		return 1;

	/* Succeeded: left is right itself or comes after it. */
	return 0;
}

/* Tells whether one sequence number is another or comes before it, modulo 2^32. */
static int
tcp_sequence_at_or_before(
	uint32_t left,
	uint32_t right)
{
	int before;

	/* The same number. */
	if (left == right)
		return 1;

	/* An earlier one. */
	before = tcp_sequence_before(left, right);
	if (before)
		return 1;

	/* Succeeded: left comes after right. */
	return 0;
}

/*
 * Gives the initial sequence number of a new connection, once its local
 * and remote addresses and ports are known.
 *
 * It is a clock that moves on once every TCP_ISN_CLOCK_US microseconds
 * plus a keyed hash of the four-tuple (RFC 6528 section 3).  A new
 * connection of a four-tuple therefore starts past where the last one did,
 * which a peer still in TIME_WAIT takes as a new connection (RFC 6191),
 * while the number of a connection of another four-tuple tells nothing of
 * where this one starts.  The hash is BLAKE2s-256 of the secret key
 * followed by the four-tuple; BLAKE2s has no length extension, so the
 * hash of a secret prefix serves as a keyed function.  A build with
 * CONFIG_TCP_ISN_WRAP_BEFORE puts the first data byte that many bytes
 * before the wrap instead, the SYN taking the number before it.
 *
 * Procedure referenced: RFC 6528 section 3 (ISN = M + F(localip,
 * localport, remoteip, remoteport, secretkey), M a timer of 4
 * microseconds, F a pseudorandom function of a secret key).
 */
static uint32_t
tcp_initial_sequence(
	const struct tcp_endpoint *endpoint)
{
	uint64_t microseconds;
	uint32_t wrap_before;
	uint32_t clock;
	uint32_t offset;

	/* A test build starts the sequence numbers just before they wrap. */
	wrap_before = (uint32_t)CONFIG_TCP_ISN_WRAP_BEFORE;
	if (wrap_before != 0U)
		return 0U - wrap_before - 1U;

	/* F of RFC 6528: the four-tuple's place in the sequence space. */
	offset = tcp_tuple_hash(endpoint, TCP_TUPLE_HASH_ISN);

	/* The clock M of RFC 6528, which wraps about every 4.8 hours. */
	microseconds = kern_ticks_to_us(clock_ticks());
	clock = (uint32_t)(microseconds / TCP_ISN_CLOCK_US);

	/* Succeeded: the clock plus the four-tuple's place in the sequence space. */
	return clock + offset;
}

/*
 * Gives a keyed hash of the connection's four-tuple: BLAKE2s-256 of the
 * secret key, the four-tuple, and for any use but the initial sequence
 * number a byte that names the use, so the values of the uses tell
 * nothing of each other.
 */
static uint32_t
tcp_tuple_hash(
	const struct tcp_endpoint *endpoint,
	uint8_t use)
{
	uint8_t tuple[TCP_TUPLE_BYTES];
	uint32_t value;
	size_t length;

	/* Lays out the four-tuple, then hashes it. */
	length = tcp_tuple_layout(endpoint, tuple);
	value = tcp_tuple_bytes_hash(tuple, length, use);

	/* Succeeded: the hash. */
	return value;
}

/*
 * Lays out a connection's four-tuple for its keyed hashes: the family,
 * then this end's address and port, then the peer's, each in network
 * byte order.  Gives its length.
 */
static size_t
tcp_tuple_layout(
	const struct tcp_endpoint *endpoint,
	uint8_t tuple[TCP_TUPLE_BYTES])
{
	size_t length;
	int ipv6;

	/* IPv6's addresses, or IPv4's (an IPv4-mapped connection's too). */
	ipv6 = inet_socket_speaks_ipv6(&endpoint->tcp.inet);
	length = 0;
	if (ipv6) {
		tuple[length] = 6U;
		length++;
		kern_memcpy(&tuple[length], endpoint->tcp.inet.local6.s6_addr, 16U);
		length += 16U;
		wire_put16(&tuple[length], endpoint->tcp.inet.local_port);
		length += 2U;
		kern_memcpy(&tuple[length], endpoint->tcp.inet.remote6.s6_addr, 16U);
		length += 16U;
		wire_put16(&tuple[length], endpoint->tcp.inet.remote_port);
		length += 2U;
	} else {
		tuple[length] = 4U;
		length++;
		wire_put32(&tuple[length], endpoint->tcp.inet.local_address);
		length += 4U;
		wire_put16(&tuple[length], endpoint->tcp.inet.local_port);
		length += 2U;
		wire_put32(&tuple[length], endpoint->tcp.inet.remote_address);
		length += 4U;
		wire_put16(&tuple[length], endpoint->tcp.inet.remote_port);
		length += 2U;
	}

	/* Succeeded: the length laid out. */
	return length;
}

/*
 * Lays out the four-tuple of a segment that came to a listener, as
 * tcp_tuple_layout lays out that of the connection it would make: the
 * address the segment came to is this end's.  Gives its length.
 */
static size_t
tcp_segment_tuple(
	const struct tcp_segment_addresses *addresses,
	uint16_t local_port,
	uint16_t remote_port,
	uint8_t tuple[TCP_TUPLE_BYTES])
{
	size_t length;

	/* IPv6's addresses, or IPv4's (one to an IPv6 listener makes an IPv4-mapped child, laid out as IPv4). */
	length = 0;
	if (addresses->family == AF_INET6) {
		tuple[length] = 6U;
		length++;
		kern_memcpy(&tuple[length], addresses->destination6.s6_addr, 16U);
		length += 16U;
		wire_put16(&tuple[length], local_port);
		length += 2U;
		kern_memcpy(&tuple[length], addresses->source6.s6_addr, 16U);
		length += 16U;
		wire_put16(&tuple[length], remote_port);
		length += 2U;
	} else {
		tuple[length] = 4U;
		length++;
		wire_put32(&tuple[length], addresses->destination);
		length += 4U;
		wire_put16(&tuple[length], local_port);
		length += 2U;
		wire_put32(&tuple[length], addresses->source);
		length += 4U;
		wire_put16(&tuple[length], remote_port);
		length += 2U;
	}

	/* Succeeded: the length laid out. */
	return length;
}

/*
 * Hashes a four-tuple laid out: BLAKE2s-256 of the secret key, the
 * four-tuple, and the use when it is not the initial sequence number's;
 * BLAKE2s has no length extension, so the hash of a secret prefix serves
 * as a keyed function.  Gives its first 32 bits.
 */
static uint32_t
tcp_tuple_bytes_hash(
	const uint8_t *tuple,
	size_t length,
	uint8_t use)
{
	struct blake2s_state hash;
	uint8_t digest[BLAKE2S_DIGEST_BYTES];
	const uint8_t *key;
	uint32_t value;

	/* Hashes the secret key, the four-tuple, and the use when it is not the initial sequence number's. */
	key = tcp_isn_key();
	blake2s_init(&hash);
	blake2s_update(&hash, key, TCP_ISN_KEY_BYTES);
	blake2s_update(&hash, tuple, length);
	if (use != TCP_TUPLE_HASH_ISN)
		blake2s_update(&hash, &use, 1U);

	/* Finishes the hash and takes the first word of the digest. */
	blake2s_final(&hash, digest);
	value = wire_get32(digest);

	/* Clears what the key went through, so the stack does not keep it. */
	kern_memset_explicit(&hash, 0, sizeof(hash));
	kern_memset_explicit(digest, 0, sizeof(digest));

	/* Succeeded: the hash's first 32 bits. */
	return value;
}

/*
 * Gives the secret key of the initial sequence numbers' hash.
 *
 * A first key made before the random number generator was seeded is
 * replaced, once, by one made at the first call after the seeding.  The
 * caller that claims the replacement writes the second key and then
 * publishes it; any other caller meanwhile goes on with the first.  The
 * numbers of a four-tuple jump once at the replacement, which only a
 * connection reopened from TIME_WAIT across it, early in boot, can notice.
 */
static const uint8_t *
tcp_isn_key(
	void)
{
	unsigned index;
	unsigned claimed;
	unsigned expected;
	int exchanged;
	int seeded;
	int error;

	/* The second key, once it is published. */
	index = atomic_load_acquire(&tcp_isn_key_index);
	if (index != 0U)
		return tcp_isn_keys[1];

	/* The first key, while it needs no successor or another caller makes one. */
	claimed = atomic_load_acquire(&tcp_isn_rekey_claimed);
	if (claimed != 0U)
		return tcp_isn_keys[0];

	/* The first key, until the generator is seeded. */
	seeded = kern_random_seeded();
	if (!seeded)
		return tcp_isn_keys[0];

	/* Claims the making of the second key; a caller that lost the race goes on with the first. */
	expected = 0U;
	exchanged = atomic_compare_exchange(&tcp_isn_rekey_claimed, &expected, 1U);
	if (!exchanged)
		return tcp_isn_keys[0];

	/* Makes the second key from the seeded generator; a failure keeps the first. */
	error = kern_random_read(tcp_isn_keys[1], TCP_ISN_KEY_BYTES, 0);
	if (error != 0)
		return tcp_isn_keys[0];

	/*
	 * Publishing the index makes every later call take the second key,
	 * whose bytes the release ordering makes visible first.
	 */
	atomic_store_release(&tcp_isn_key_index, 1U);

	/* Succeeded: the second key. */
	return tcp_isn_keys[1];
}

/*
 * Makes the first secret key of the initial sequence numbers' hash, as
 * TCP starts.
 *
 * The random number generator is up by then but may not be seeded: a
 * platform without an entropy source of its own seeds it from the timing
 * of the first timer ticks, and until then its output comes from the wall
 * clock and the counter alone.  It is not waited for, since TCP starts
 * during boot; tcp_isn_key() replaces such a key once the generator is
 * seeded.  A generator not up at all leaves the first key zero, to be
 * replaced the same way.
 */
static void
tcp_isn_key_init(
	void)
{
	int seeded;
	int error;

	/* Whether the generator was seeded before the key is drawn from it. */
	seeded = kern_random_seeded();

	/* Draws the first key without waiting for the seed. */
	error = kern_random_read(tcp_isn_keys[0], TCP_ISN_KEY_BYTES, 0);

	/*
	 * A key drawn from a seeded generator is kept for good: marking the
	 * replacement as claimed means no caller makes a second key.
	 */
	if (error == 0 && seeded)
		atomic_store_release(&tcp_isn_rekey_claimed, 1U);
}

/*
 * Gives the retransmission timeout after a number of resends.
 *
 * The connection's timeout (rto, in ticks; see tcp_rto_locked) doubles for
 * each resend (RFC 6298 section 5.5) and stops at
 * TCP_RETRANSMIT_TIMEOUT_MAX.
 */
static uint64_t
tcp_backoff_timeout(
	uint64_t rto,
	unsigned count)
{
	uint64_t timeout;
	unsigned index;

	/* Doubles the connection's timeout once per resend, until it reaches the longest. */
	timeout = rto;
	for (index = 0; index < count; index++) {
		timeout *= 2U;
		if (timeout >= TCP_RETRANSMIT_TIMEOUT_MAX)
			break;
	}

	/* A doubling past the longest timeout is held at it. */
	if (timeout > TCP_RETRANSMIT_TIMEOUT_MAX)
		timeout = TCP_RETRANSMIT_TIMEOUT_MAX;

	/* Succeeded: the timeout the next deadline waits. */
	return timeout;
}

/*
 * Gives a connection's retransmission timeout before any backoff, in ticks,
 * under the socket lock: the one its round-trip estimate gives, or the
 * initial second before the first sample (RFC 6298 section 2.1).
 */
static uint64_t
tcp_rto_locked(
	const struct tcp_endpoint *endpoint)
{
	/* No sample yet. */
	if (endpoint->tcp.rto == 0)
		return TCP_INITIAL_RTO;

	/* Succeeded: the estimate's timeout. */
	return endpoint->tcp.rto;
}

/*
 * Takes the round-trip sample of the segment being timed, which an
 * acknowledgement has just covered, under the socket lock (RFC 6298
 * section 2).
 *
 * The sample is the microseconds since the segment was handed to the
 * device, on the TCP clock (tcp_now_us).  The first sets
 * SRTT to it and RTTVAR to half of it; each later one moves RTTVAR a
 * quarter and SRTT an eighth of the way.  The timeout is then SRTT +
 * max(G, 4 RTTVAR, TCP_RTO_MIN_TERM_US), G being one tick, rounded up to a
 * tick and at most TCP_RETRANSMIT_TIMEOUT_MAX.
 */
static void
tcp_rtt_sample_us_locked(
	struct tcp_endpoint *endpoint,
	uint32_t sample_us)
{
	uint64_t sample;
	uint64_t variation;
	uint64_t difference;
	uint64_t term;
	uint64_t granularity;
	uint64_t timeout_us;
	uint64_t timeout;

	/* A valid sample ends the backoff (RFC 6298 section 5 note). */
	endpoint->tcp.rto_backoff = 0;

	/* The sample, bounded so the sums below stay small. */
	sample = sample_us;
	if (sample > TCP_RTT_SAMPLE_MAX_US)
		sample = TCP_RTT_SAMPLE_MAX_US;

	/* The first sample (RFC 6298 section 2.2), or a later one (section 2.3). */
	if (endpoint->tcp.rtt_samples == 0) {
		endpoint->tcp.srtt_us = (uint32_t)sample;
		endpoint->tcp.rttvar_us = (uint32_t)(sample / 2U);
	} else {
		/* |SRTT - R|, taken before SRTT moves. */
		if (endpoint->tcp.srtt_us > sample) {
			difference = endpoint->tcp.srtt_us - sample;
		} else {
			difference = sample - endpoint->tcp.srtt_us;
		}

		/* RTTVAR a quarter of the way to the difference, then SRTT an eighth of the way to the sample. */
		variation = ((uint64_t)endpoint->tcp.rttvar_us * 3U + difference) / 4U;
		endpoint->tcp.rttvar_us = (uint32_t)variation;
		endpoint->tcp.srtt_us = (uint32_t)(((uint64_t)endpoint->tcp.srtt_us * 7U + sample) / 8U);
	}

	/* One more sample, the count held at its largest. */
	if (endpoint->tcp.rtt_samples != UINT32_MAX)
		endpoint->tcp.rtt_samples++;

	/* The term added to SRTT: the largest of the clock's tick, 4 RTTVAR and the least term. */
	granularity = (kern_clock_resolution_ns() + 999U) / 1000U;
	term = (uint64_t)endpoint->tcp.rttvar_us * 4U;
	if (term < granularity)
		term = granularity;
	if (term < TCP_RTO_MIN_TERM_US)
		term = TCP_RTO_MIN_TERM_US;
	timeout_us = endpoint->tcp.srtt_us + term;

	/*
	 * In ticks, rounded up, and one tick more: a deadline counted from
	 * the tick a segment went in can expire up to a tick before the
	 * timeout has really passed (a peer whose
	 * delayed acknowledgement comes just at the least term).  No longer
	 * than the longest timeout.
	 */
	timeout = kern_us_to_ticks(timeout_us) + 1U;
	if (timeout > TCP_RETRANSMIT_TIMEOUT_MAX)
		timeout = TCP_RETRANSMIT_TIMEOUT_MAX;
	endpoint->tcp.rto = timeout;
}

/*
 * Forgets a connection's round-trip estimate, under the socket lock: a new
 * connect measures its own, starting from the initial second.
 */
static void
tcp_rtt_forget_locked(
	struct tcp_endpoint *endpoint)
{
	/* No sample, no timeout of its own, no backoff, nothing timed. */
	endpoint->tcp.rtt_samples = 0;
	endpoint->tcp.srtt_us = 0;
	endpoint->tcp.rttvar_us = 0;
	endpoint->tcp.rto = 0;
	endpoint->tcp.rto_backoff = 0;
	endpoint->tcp.syn_timed_out = 0;
	endpoint->tcp.recovery = 0;
	endpoint->tcp.recovery_by_timeout = 0;
	endpoint->tcp.dupack_guard = 0;
	endpoint->tcp.duplicate_acks = 0;
	endpoint->tcp.persist = 0;
	endpoint->tcp.persist_shift = 0;
	endpoint->tcp.unack_since = 0;
}

/*
 * Takes what the handshake measured, under the socket lock, as an
 * acknowledgement of this end's SYN (or SYN-ACK) completes it, before the
 * ring is emptied.
 *
 * The SYN timed and never resent gives the first sample.  One whose timer
 * expired, or whose SYN-ACK was sent again for a repeated SYN, gives none
 * (Karn's rule), and the data then starts with a timeout of three seconds
 * rather than the initial one (RFC 6298 section 5.7).  Either way the
 * backoff of the handshake ends: the data has its own timeout.  The caller
 * calls this before tcp_retransmit_reset() empties the ring.
 */
static void
tcp_rtt_handshake_locked(
	struct tcp_endpoint *endpoint,
	uint32_t acknowledgement)
{
	struct tcp_pending *syn;
	uint32_t sample_us;
	unsigned sent;
	int covered;

	/* The SYN, the oldest segment sent, never resent and acknowledged now. */
	covered = 0;
	syn = NULL;
	sent = tcp_sent_count_locked(endpoint);
	if (sent != 0 && endpoint->tcp.syn_timed_out == 0) {
		syn = &endpoint->tcp.send_queue[endpoint->tcp.send_first];
		covered = tcp_sequence_at_or_before(syn->sequence + syn->advance, acknowledgement);
	}

	/* A SYN sent once gives an unambiguous round trip. */
	if (covered && syn->retransmitted == 0) {
		sample_us = tcp_now_us() - syn->sent_us;
		tcp_rtt_sample_us_locked(endpoint, sample_us);
	}

	/* A SYN resent, without a sample. */
	if (endpoint->tcp.syn_timed_out != 0 && endpoint->tcp.rtt_samples == 0)
		endpoint->tcp.rto = TCP_SYN_RETRIED_RTO;

	/* The data starts without the handshake's backoff. */
	endpoint->tcp.rto_backoff = 0;
	endpoint->tcp.syn_timed_out = 0;
}

/*
 * Tells whether the timer has resent the oldest segment for long enough to
 * give the attempt up, under the socket lock.
 *
 * The first timeout since the peer last answered starts the count; R2 runs
 * from it, three minutes while the connection is still being set up (a
 * SYN is what is resent) and 100 seconds after (RFC 1122 section 4.2.3.5).
 */
static int
tcp_retransmit_given_up_locked(
	struct tcp_endpoint *endpoint,
	uint64_t now)
{
	uint64_t limit;

	/* The first timeout since the peer answered starts the time R2 counts. */
	if (endpoint->tcp.retransmit_since == 0) {
		endpoint->tcp.retransmit_since = now;
		return 0;
	}

	/* A connection being set up resends its SYN for longer than one that carries data. */
	if (endpoint->tcp.state == TCP_SYN_SENT ||
	    endpoint->tcp.state == TCP_SYN_RECEIVED) {
		limit = kern_ms_to_ticks(TCP_GIVE_UP_SYN_MS);
	} else {
		limit = kern_ms_to_ticks(TCP_GIVE_UP_DATA_MS);
	}

	/* R2 has not passed yet: the segment is resent again. */
	if (now - endpoint->tcp.retransmit_since < limit)
		return 0;

	/* Succeeded: R2 has passed without an answer, so the attempt is given up. */
	return 1;
}

/*
 * Tells how a reset of a connection past its SYN is taken, under the socket
 * lock (RFC 9293 section 3.10.7.4, RFC 5961 section 3.2).
 *
 * A reset whose sequence number is the next one expected resets the
 * connection.  One elsewhere within the window this end advertised is
 * answered by an acknowledgement, which a peer that really reset answers
 * with a reset of the right number; a blind reset from someone who does
 * not know the number ends nothing.  Any other is ignored.
 */
static enum tcp_reset_check
tcp_reset_check_locked(
	const struct tcp_endpoint *endpoint,
	uint32_t sequence)
{
	uint32_t offset;

	/* The next sequence number expected resets the connection. */
	if (sequence == endpoint->tcp.receive_next)
		return TCP_RESET_ACCEPT;

	/* Elsewhere in the window this end last advertised: the peer is asked again. */
	offset = sequence - endpoint->tcp.receive_next;
	if (offset < (uint32_t)endpoint->tcp.advertised_window)
		return TCP_RESET_CHALLENGE;

	/* Succeeded: outside the window, the reset is not this connection's. */
	return TCP_RESET_IGNORE;
}

/*
 * Tells whether an acceptable acknowledgement may set the peer's window,
 * under the socket lock (RFC 9293 section 3.10.7.4).
 *
 * It may when its segment is newer than the one the window came from:
 * a later sequence number (SND.WL1), or the same one and an
 * acknowledgement at least as far (SND.WL2).  The caller has checked that
 * the acknowledgement lies within what was sent.
 */
static int
tcp_send_window_update_allowed_locked(
	const struct tcp_endpoint *endpoint,
	uint32_t sequence,
	uint32_t acknowledgement)
{
	int newer;

	/* A segment from later in the peer's sequence space. */
	newer = tcp_sequence_before(endpoint->tcp.send_window_sequence, sequence);
	if (newer)
		return 1;

	/* An older segment never sets the window. */
	if (sequence != endpoint->tcp.send_window_sequence)
		return 0;

	/* The same segment number with an acknowledgement as far or farther. */
	newer = tcp_sequence_at_or_before(endpoint->tcp.send_window_acknowledgement, acknowledgement);
	if (newer)
		return 1;

	/* Succeeded: the window came from a newer acknowledgement, which stands. */
	return 0;
}

/*
 * Tells whether the oldest segment sent went out as a probe of a window
 * that could not take it and now fits the window the peer advertises,
 * under the socket lock.
 */
static int
tcp_probe_fits_locked(
	const struct tcp_endpoint *endpoint)
{
	const struct tcp_pending *oldest;
	uint32_t end;

	/* No probe: an ordinary segment, which a reopened window says nothing of. */
	oldest = &endpoint->tcp.send_queue[endpoint->tcp.send_first];
	if (oldest->probe == 0)
		return 0;

	/* The window does not reach its end yet: the timer probes again. */
	end = oldest->sequence + oldest->advance - endpoint->tcp.send_unacknowledged;
	if (end > (uint32_t)endpoint->tcp.peer_window)
		return 0;

	/* Succeeded: the probe fits now. */
	return 1;
}

/*
 * Tells whether a connection is in the persist state, under the socket
 * lock: a data segment is the oldest sent and the window the peer
 * advertises cannot take it, in a state that sends data.
 */
static int
tcp_persist_applies_locked(
	const struct tcp_endpoint *endpoint)
{
	const struct tcp_pending *oldest;
	unsigned sent;
	int fits;

	/*
	 * A state with data to send: before the handshake there is no window,
	 * after this end's FIN is taken no data.
	 */
	if (endpoint->tcp.state != TCP_ESTABLISHED &&
	    endpoint->tcp.state != TCP_CLOSE_WAIT &&
	    endpoint->tcp.state != TCP_FIN_WAIT_1 &&
	    endpoint->tcp.state != TCP_CLOSING &&
	    endpoint->tcp.state != TCP_LAST_ACK)
		return 0;

	/* A data segment sent and not acknowledged. */
	sent = tcp_sent_count_locked(endpoint);
	if (sent == 0)
		return 0;
	oldest = &endpoint->tcp.send_queue[endpoint->tcp.send_first];
	if (oldest->length == 0)
		return 0;

	/* The window takes it: the retransmission timer's, not the persist timer's. */
	fits = tcp_oldest_fits_window_locked(endpoint);
	if (fits)
		return 0;

	/* Succeeded: the window is too small for it. */
	return 1;
}

/*
 * Gives the persist timer's next interval, under the socket lock: the RTO
 * times the persist backoff's step, held between 5 and 60 seconds
 * (FreeBSD's tcp_setpersist).
 */
static uint64_t
tcp_persist_interval_locked(
	const struct tcp_endpoint *endpoint)
{
	uint64_t interval;
	unsigned shift;

	/* The RTO times the step's multiple. */
	shift = endpoint->tcp.persist_shift;
	if (shift > TCP_PERSIST_SHIFT_MAX)
		shift = TCP_PERSIST_SHIFT_MAX;
	interval = tcp_rto_locked(endpoint) * tcp_persist_backoff[shift];

	/* Held between the least and the most. */
	if (interval < TCP_PERSIST_MIN)
		interval = TCP_PERSIST_MIN;
	if (interval > TCP_PERSIST_MAX)
		interval = TCP_PERSIST_MAX;

	/* Succeeded: the interval in ticks. */
	return interval;
}

/*
 * Tells whether the persist timer gives a connection up, under the socket
 * lock (FreeBSD's tcp_timer_persist).
 *
 * A peer that answers (last_receive keeps moving) is never given up here
 * (RFC 1122 section 4.2.2.17); TCP_MAXUNACKTIME is the way to drop one.  A
 * silent one is given up after the last backoff step and an idle of
 * min(2 hours, RTO x 2559), or after 60 seconds once this end has closed.
 */
static int
tcp_persist_given_up_locked(
	const struct tcp_endpoint *endpoint,
	uint64_t now)
{
	uint64_t idle;
	uint64_t limit;

	/* The time since the peer last sent anything. */
	idle = now - endpoint->tcp.last_receive;

	/* After every backoff step, silent for the longest idle. */
	limit = tcp_rto_locked(endpoint) * TCP_PERSIST_TOTAL_BACKOFF;
	if (limit > TCP_PERSIST_IDLE_MAX)
		limit = TCP_PERSIST_IDLE_MAX;
	if (endpoint->tcp.persist_shift >= TCP_PERSIST_SHIFT_MAX && idle >= limit)
		return 1;

	/* Closed by this end (FIN_WAIT_1, CLOSING, LAST_ACK), silent for a minute. */
	if (endpoint->tcp.state == TCP_FIN_WAIT_1 ||
	    endpoint->tcp.state == TCP_CLOSING ||
	    endpoint->tcp.state == TCP_LAST_ACK) {
		if (idle >= TCP_PERSIST_CLOSED_IDLE)
			return 1;
	}

	/* Succeeded: the window is probed again. */
	return 0;
}

/*
 * Tells whether a connection's data has made no progress for its
 * TCP_MAXUNACKTIME, under the socket lock.
 */
static int
tcp_maxunack_expired_locked(
	const struct tcp_endpoint *endpoint,
	uint64_t now)
{
	/* The option is off. */
	if (endpoint->tcp.maxunack == 0)
		return 0;

	/* Nothing waits for an acknowledgement. */
	if (endpoint->tcp.unack_since == 0)
		return 0;

	/* Queued after this pass read the clock (by another CPU). */
	if (now < endpoint->tcp.unack_since)
		return 0;

	/* Not that long yet. */
	if (now - endpoint->tcp.unack_since < endpoint->tcp.maxunack)
		return 0;

	/* Succeeded: no progress for that long. */
	return 1;
}

/*
 * Reports whether an endpoint has no timer, output retry, or orphan state
 * armed, without taking its socket lock.
 *
 * A thread that arms a deadline writes it under the socket lock and then
 * wakes the network worker (or is the worker itself), while the worker
 * samples worker_generation under input_lock before collecting deadlines,
 * so any deadline whose wakeup ran is visible here.  On 32-bit platforms a
 * 64-bit load may split in two, which is safe because only zero vs.
 * non-zero is tested and any non-zero half falls back to the lock.
 */
static int
tcp_timer_idle(
	const struct tcp_endpoint *endpoint)
{
	if (__atomic_load_n(&endpoint->close_deadline, __ATOMIC_RELAXED) != 0U)
		return 0;
	if (__atomic_load_n(&endpoint->orphaned, __ATOMIC_RELAXED) != 0U)
		return 0;
	if (__atomic_load_n(&endpoint->tcp.output_retry_on_pass,
	    __ATOMIC_RELAXED) != 0U)
		return 0;
	if (__atomic_load_n(&endpoint->tcp.output_retry_deadline,
	    __ATOMIC_RELAXED) != 0U)
		return 0;
	if (__atomic_load_n(&endpoint->tcp.unack_since, __ATOMIC_RELAXED) != 0U)
		return 0;
	if (__atomic_load_n(&endpoint->tcp.loss_deadline,
	    __ATOMIC_RELAXED) != 0U)
		return 0;
	if (__atomic_load_n(&endpoint->tcp.send_count, __ATOMIC_RELAXED) != 0U)
		return 0;
	if (__atomic_load_n(&endpoint->tcp.keepalive_deadline,
	    __ATOMIC_RELAXED) != 0U)
		return 0;
	return 1;
}

/*
 * Tells whether a pass of the timer has anything to do for a connection
 * (the lock held): one of its deadlines has come, an output retry is set
 * (which the pass also clears when nothing waits for it any more), or it is
 * orphaned and has closed.  Whatever tcp_timer_next_deadline gives as passed
 * is due here, or the worker would neither do it nor sleep.
 */
static int
tcp_timer_due_locked(
	const struct tcp_endpoint *endpoint,
	uint64_t now)
{
	unsigned sent;
	int expired;

	/* The end of TIME_WAIT or of an orphaned connection's wait. */
	if (endpoint->close_deadline != 0 && endpoint->close_deadline <= now)
		return 1;

	/* An orphaned connection that has closed drops its own reference. */
	if (endpoint->orphaned != 0 && endpoint->tcp.state == TCP_CLOSED)
		return 1;

	/* An output retry. */
	if (endpoint->tcp.output_retry_on_pass != 0 || endpoint->tcp.output_retry_deadline != 0)
		return 1;

	/* No progress for TCP_MAXUNACKTIME. */
	expired = tcp_maxunack_expired_locked(endpoint, now);
	if (expired)
		return 1;

	/* The tail loss probe or RACK's reordering timer. */
	if (endpoint->tcp.loss_deadline != 0 && endpoint->tcp.loss_deadline <= now)
		return 1;

	/* The retransmission of the oldest segment sent, or a probe of the window. */
	sent = tcp_sent_count_locked(endpoint);
	if (sent != 0 && endpoint->tcp.retransmit_deadline <= now)
		return 1;

	/* The idle probe. */
	if (endpoint->tcp.send_count == 0 &&
	    endpoint->tcp.keepalive_deadline != 0 &&
	    endpoint->tcp.keepalive_deadline <= now)
		return 1;

	/* Nothing is due. */
	return 0;
}

/*
 * Leaves the persist state, under the socket lock: the window has opened,
 * the probe was answered, or the timer resends a segment the window takes.
 * The backoff of a step starts over the next time (FreeBSD's t_rxtshift).
 */
static void
tcp_persist_leave_locked(
	struct tcp_endpoint *endpoint)
{
	/* Out of the state, its backoff back at the first step. */
	endpoint->tcp.persist = 0;
	endpoint->tcp.persist_shift = 0;
}

/*
 * Tells whether the oldest segment sent fits the window the peer
 * advertises, under the socket lock: while it does
 * not, the peer's acknowledgements answer a closed window.
 */
static int
tcp_oldest_fits_window_locked(
	const struct tcp_endpoint *endpoint)
{
	const struct tcp_pending *oldest;
	uint32_t end;

	/* The oldest segment's end, from SND.UNA. */
	oldest = &endpoint->tcp.send_queue[endpoint->tcp.send_first];
	end = oldest->sequence + oldest->advance - endpoint->tcp.send_unacknowledged;

	/* Beyond the window. */
	if (end > (uint32_t)endpoint->tcp.peer_window)
		return 0;

	/* Succeeded: it fits. */
	return 1;
}

/* Reports the sequence space the outstanding segments occupy. */
static uint32_t
tcp_in_flight(
	const struct tcp_endpoint *endpoint)
{
	/* Returns the computed result. */
	return endpoint->tcp.send_next - endpoint->tcp.send_unacknowledged;
}

/*
 * Reads the maximum segment size a SYN offers (RFC 9293 section 3.2), or
 * 0 when it offers none.  The options end at the header's end, at an end
 * of options, or at one whose length does not fit.
 */
static uint32_t
tcp_syn_offered_mss(
	const struct tcp_wire *tcp,
	size_t header_length)
{
	const uint8_t *options;
	size_t length;
	size_t at;
	uint8_t kind;
	uint8_t size;

	/* The options between the fixed header and the data. */
	options = (const uint8_t *)(tcp + 1);
	length = header_length - sizeof(*tcp);

	/* Each option in turn until the MSS is found or the options end. */
	at = 0;
	while (at < length) {
		kind = options[at];
		if (kind == TCP_OPTION_END)
			break;
		if (kind == TCP_OPTION_NOP) {
			at++;
			continue;
		}

		/* An option with a length: one that does not fit ends the list. */
		if (at + 1U >= length)
			break;
		size = options[at + 1U];
		if (size < 2U || at + size > length)
			break;

		/* The MSS option: kind 2, length 4, the size in network order. */
		if (kind == TCP_OPTION_MSS && size == 4U)
			return ((uint32_t)options[at + 2U] << 8) | options[at + 3U];
		at += size;
	}

	/* None offered. */
	return 0;
}

/*
 * Reads the window scale shift a SYN offers (RFC 7323 section 2.2), no
 * more than 14, or -1 when it offers none.
 */
static int
tcp_syn_offered_wscale(
	const struct tcp_wire *tcp,
	size_t header_length)
{
	const uint8_t *options;
	size_t length;
	size_t at;
	uint8_t kind;
	uint8_t size;
	unsigned shift;

	/* The options between the fixed header and the data. */
	options = (const uint8_t *)(tcp + 1);
	length = header_length - sizeof(*tcp);

	/* Each option in turn until the window scale is found or the options end. */
	at = 0;
	while (at < length) {
		kind = options[at];
		if (kind == TCP_OPTION_END)
			break;
		if (kind == TCP_OPTION_NOP) {
			at++;
			continue;
		}

		/* An option with a length: one that does not fit ends the list. */
		if (at + 1U >= length)
			break;
		size = options[at + 1U];
		if (size < 2U || at + size > length)
			break;

		/* The window scale option: kind 3, length 3, the shift (a larger one is taken as 14). */
		if (kind == TCP_OPTION_WSCALE && size == 3U) {
			shift = options[at + 2U];
			if (shift > TCP_WSCALE_MAX)
				shift = TCP_WSCALE_MAX;
			return (int)shift;
		}

		/* Any other option is skipped by its length. */
		at += size;
	}

	/* None offered. */
	return -1;
}

/* Tells whether a SYN offers SACK-Permitted (RFC 2018 section 2: kind 4, length 2). */
static int
tcp_syn_offered_sack(
	const struct tcp_wire *tcp,
	size_t header_length)
{
	const uint8_t *options;
	size_t length;
	size_t at;
	uint8_t kind;
	uint8_t size;

	/* The options between the fixed header and the data. */
	options = (const uint8_t *)(tcp + 1);
	length = header_length - sizeof(*tcp);

	/* Each option in turn until SACK-Permitted is found or the options end. */
	at = 0;
	while (at < length) {
		kind = options[at];

		/* The end of the options. */
		if (kind == TCP_OPTION_END)
			break;

		/* A padding byte is a single byte long. */
		if (kind == TCP_OPTION_NOP) {
			at++;
			continue;
		}

		/* An option with a length: one that does not fit ends the list. */
		if (at + 1U >= length)
			break;

		/* Reads the option's length. */
		size = options[at + 1U];

		/* A length too short or running past the options ends the list. */
		if (size < 2U || at + size > length)
			break;

		/* Reports the SYN as offering SACK-Permitted. */
		if (kind == TCP_OPTION_SACK_PERMITTED && size == 2U)
			return 1;

		/* Any other option is skipped by its length. */
		at += size;
	}

	/* None offered. */
	return 0;
}

/*
 * Reads a segment's timestamps option (RFC 7323 section 3.2): its TSval
 * and TSecr, reporting whether the segment carries one.  The layout this
 * end and most others send (two NOPs, then the option) is read at once;
 * any other is found by walking the options.
 */
static int
tcp_timestamp_option(
	const struct tcp_wire *tcp,
	size_t header_length,
	uint32_t *value,
	uint32_t *echo)
{
	const uint8_t *options;
	size_t length;
	size_t at;
	uint8_t kind;
	uint8_t size;

	/* The options between the fixed header and the data. */
	options = (const uint8_t *)(tcp + 1);
	length = header_length - sizeof(*tcp);

	/* The usual layout, first in the options. */
	if (length >= TCP_TIMESTAMP_BYTES &&
	    options[0] == TCP_OPTION_NOP &&
	    options[1] == TCP_OPTION_NOP &&
	    options[2] == TCP_OPTION_TIMESTAMP &&
	    options[3] == TCP_TIMESTAMP_LENGTH) {
		*value = wire_get32(options + 4U);
		*echo = wire_get32(options + 8U);
		return 1;
	}

	/* Each option in turn until the timestamps are found or the options end. */
	at = 0;
	while (at < length) {
		kind = options[at];

		/* The end of the options. */
		if (kind == TCP_OPTION_END)
			break;

		/* A padding byte is a single byte long. */
		if (kind == TCP_OPTION_NOP) {
			at++;
			continue;
		}

		/* An option with a length: one that does not fit ends the list. */
		if (at + 1U >= length)
			break;

		/* Reads the option's length. */
		size = options[at + 1U];

		/* A length too short or running past the options ends the list. */
		if (size < 2U || at + size > length)
			break;

		/* Reports the timestamps. */
		if (kind == TCP_OPTION_TIMESTAMP && size == TCP_TIMESTAMP_LENGTH) {
			*value = wire_get32(options + at + 2U);
			*echo = wire_get32(options + at + 6U);
			return 1;
		}

		/* Any other option is skipped by its length. */
		at += size;
	}

	/* None carried. */
	return 0;
}

/*
 * Gives the offset of a connection's timestamps (RFC 7323 section 7.1): a
 * keyed hash of its four-tuple, so the TSval tells nothing of the host's
 * clock, while a later connection of the same four-tuple continues from
 * where the last one's TSval stood (which a peer in TIME_WAIT checks).
 */
static uint32_t
tcp_timestamp_offset(
	const struct tcp_endpoint *endpoint)
{
	uint32_t offset;

	/* Succeeded: the four-tuple's hash for the timestamps. */
	offset = tcp_tuple_hash(endpoint, TCP_TUPLE_HASH_TIMESTAMP);
	return offset;
}

/* Gives the TSval the connection sends now: the millisecond clock plus its offset. */
static uint32_t
tcp_timestamp_now(
	const struct tcp_endpoint *endpoint)
{
	uint32_t value;

	/* Succeeded: the clock moved by the offset, modulo 2^32. */
	value = tcp_now_ms() + endpoint->tcp.ts_offset;
	return value;
}

/*
 * Gives the TSval a segment of the connection carries: the clock, but never
 * earlier than the last one stamped (RFC 7323 section 5.4 asks the values
 * sent to be monotonic), which stamps made on processors whose clocks
 * differ a little would otherwise break.  Taken without the socket lock,
 * by compare and exchange.  Two segments stamped at once by two senders
 * may still reach the device the other way round; the peer's PAWS allows
 * a millisecond for that (TCP_PAWS_WINDOW).
 */
static uint32_t
tcp_timestamp_stamp(
	struct tcp_endpoint *endpoint)
{
	unsigned last;
	uint32_t value;
	int later;
	int swapped;

	/* The clock now, against the last one stamped. */
	value = tcp_timestamp_now(endpoint);
	last = atomic_load_acquire(&endpoint->tcp.ts_last_sent);
	for (;;) {
		/* Not later than the last: the last again. */
		later = tcp_sequence_before(last, value);
		if (!later)
			return last;

		/* Later: it becomes the last, unless another stamp moved it meanwhile. */
		swapped = atomic_compare_exchange(&endpoint->tcp.ts_last_sent, &last, value);
		if (swapped)
			return value;
	}
}

/*
 * Tells whether PAWS (RFC 7323 section 5.3) rejects a segment that
 * carries a TSval older than TS.Recent by more than TCP_PAWS_WINDOW
 * (compared modulo 2^32, as sequence numbers are), unless TS.Recent has
 * not been renewed for 24 days (section 5.5); net.tcpstats counts a
 * rejected one.  A segment accepted that starts at or before the next
 * byte expected renews TS.Recent (section 4.3), never back to an older
 * TSval, so the echo answers the segment that moved the acknowledgement
 * and never one held ahead of a gap.  The caller holds the socket lock.
 */
static int
tcp_paws_rejects_locked(
	struct tcp_endpoint *endpoint,
	uint32_t sequence,
	uint32_t value,
	uint64_t now)
{
	int rejected;
	int older;
	int stale;
	int renews;

	/* A TSval older by more than the window against a TS.Recent still valid. */
	rejected = tcp_paws_old_locked(endpoint, value, now);
	if (rejected) {
		endpoint->tcp.counters.paws_drops++;
		return 1;
	}

	/* TS.Recent from the segment the next acknowledgement answers, not set back. */
	stale = now - endpoint->tcp.ts_recent_ticks > TCP_PAWS_IDLE;
	older = tcp_sequence_before(value, endpoint->tcp.ts_recent);
	renews = tcp_sequence_at_or_before(sequence, endpoint->tcp.receive_next);
	if (renews && (!older || stale)) {
		endpoint->tcp.ts_recent = value;
		endpoint->tcp.ts_recent_ticks = now;
	}

	/* Succeeded: the segment goes on. */
	return 0;
}

/*
 * Reports whether a TSval is that of an old duplicate (PAWS): older by more
 * than the window than a TS.Recent still valid at now.  Changes nothing.
 * The caller holds the socket lock.
 */
static int
tcp_paws_old_locked(
	const struct tcp_endpoint *endpoint,
	uint32_t value,
	uint64_t now)
{
	int too_old;

	/* Not older than the window. */
	too_old = tcp_sequence_before(value + TCP_PAWS_WINDOW, endpoint->tcp.ts_recent);
	if (!too_old)
		return 0;

	/* TS.Recent too old itself to say anything (section 5.5). */
	if (now - endpoint->tcp.ts_recent_ticks > TCP_PAWS_IDLE)
		return 0;

	/* Succeeded: an old one. */
	return 1;
}

/*
 * Adds a block of kept segments, cut to what lies above the
 * acknowledgement it goes with (a block at or below it would read as a
 * D-SACK, RFC 2883), and returns the count of blocks then.
 */
static unsigned
tcp_sack_block_add(
	uint32_t blocks[TCP_SACK_BLOCKS_MAX][2],
	unsigned count,
	uint32_t start,
	uint32_t end,
	uint32_t acknowledgement)
{
	int taken;
	int below;

	/* Wholly taken already: none. */
	taken = tcp_sequence_at_or_before(end, acknowledgement);
	if (taken)
		return count;

	/* Cuts the block to start at the acknowledgement when it began below it. */
	below = tcp_sequence_before(start, acknowledgement);
	if (below)
		start = acknowledgement;

	/* Records the block. */
	blocks[count][0] = start;
	blocks[count][1] = end;

	/* Succeeded: one more. */
	return count + 1U;
}

/*
 * Fills the SACK blocks an acknowledgement reports (RFC 2018 section 4,
 * RFC 2883), each its left edge and the sequence after its right, and
 * returns how many, no more than limit (two or more): first a duplicate's
 * range the last segment in brought (D-SACK, reported once), then the
 * block of the segments kept ahead of a gap that holds the one kept last,
 * then the other kept blocks from the highest down.  Kept segments that
 * touch or overlap make one block.
 */
static unsigned
tcp_sack_blocks(
	struct tcp_endpoint *endpoint,
	uint32_t blocks[TCP_SACK_BLOCKS_MAX][2],
	unsigned limit,
	uint32_t *acknowledgement)
{
	struct tcp_socket *tcp = &endpoint->tcp;
	unsigned long irq;
	unsigned count;
	unsigned index;
	unsigned first;
	uint32_t start;
	uint32_t end;
	uint32_t entry_end;
	uint32_t recent_start;
	int recent_found;
	int joins;
	int longer;
	int from_start;
	int before_end;

	/* Reports nothing when no segment is kept and no duplicate is owed, read without the lock (most acknowledgements). */
	count = 0;
	if (tcp->reorder_count == 0 && tcp->dsack_pending == 0)
		return 0;

	/* Reads the kept segments and the owed duplicate under the socket lock. */
	irq = spin_lock_irqsave(&tcp->inet.socket.lock);

	/* The acknowledgement the blocks go with, read with them. */
	*acknowledgement = tcp->receive_next;

	/* A duplicate's range, once. */
	if (tcp->dsack_pending != 0) {
		blocks[count][0] = tcp->dsack_start;
		blocks[count][1] = tcp->dsack_end;
		count++;
		tcp->dsack_pending = 0;
	}

	/* The block that holds the segment kept last, found from the lowest. */
	recent_found = 0;
	recent_start = 0;
	index = 0;
	while (tcp->sack_recent_set != 0 && index < tcp->reorder_count) {
		start = tcp->reorder_sequence[index];
		end = start + tcp->reorder_length[index];
		index++;

		/* The segments that touch or overlap it join it. */
		for (;;) {
			/* The last kept segment ends the block. */
			if (index >= tcp->reorder_count)
				break;

			/* A segment starting beyond the block's end leaves a gap, which ends it. */
			joins = tcp_sequence_at_or_before(tcp->reorder_sequence[index], end);
			if (!joins)
				break;

			/* Extends the block over the segment when it reaches further. */
			entry_end = tcp->reorder_sequence[index] + tcp->reorder_length[index];
			longer = tcp_sequence_before(end, entry_end);
			if (longer)
				end = entry_end;

			/* Moves on to the next kept segment. */
			index++;
		}

		/* The block reported first when it holds the segment kept last. */
		from_start = tcp_sequence_at_or_before(start, tcp->sack_recent);
		before_end = tcp_sequence_before(tcp->sack_recent, end);
		if (from_start && before_end) {
			recent_found = 1;
			recent_start = start;
			count = tcp_sack_block_add(blocks, count, start, end, *acknowledgement);
			break;
		}
	}

	/* The others from the highest down, each from its last segment back to its first. */
	index = tcp->reorder_count;
	while (index > 0 && count < limit) {
		index--;
		start = tcp->reorder_sequence[index];
		end = start + tcp->reorder_length[index];
		first = index;
		for (;;) {
			/* The lowest kept segment ends the block. */
			if (first == 0)
				break;

			/* A segment ending below the block's start leaves a gap, which ends it. */
			entry_end = tcp->reorder_sequence[first - 1U] + tcp->reorder_length[first - 1U];
			joins = tcp_sequence_at_or_before(start, entry_end);
			if (!joins)
				break;

			/* Takes the segment into the block, which then starts there. */
			first--;
			start = tcp->reorder_sequence[first];

			/* Extends the block's end when the segment reaches further. */
			longer = tcp_sequence_before(end, entry_end);
			if (longer)
				end = entry_end;
		}

		/* The next block down starts below this one. */
		index = first;

		/* The block reported first is not repeated. */
		if (recent_found && start == recent_start)
			continue;

		/* Adds the block. */
		count = tcp_sack_block_add(blocks, count, start, end, *acknowledgement);
	}

	spin_unlock_irqrestore(&tcp->inet.socket.lock, irq);

	/* Succeeded: the blocks filled. */
	return count;
}

/*
 * Marks the sent segments that an acknowledgement's SACK blocks report
 * held (RFC 2018 section 3, RFC 6675 section 4), each wholly within one
 * block, and returns how many it newly marks, or -1 when the segment
 * carries no SACK option.  A block is read modulo 2^32 and cut to what
 * lies between the acknowledgement and the most ever sent; one whose
 * edges are out of order says nothing.  A short segment held no longer
 * makes Nagle's algorithm wait, and a resend not held while a later one is
 * makes its segment a hole again.  The caller holds the socket lock.
 */
static int
tcp_sack_take_locked(
	struct tcp_endpoint *endpoint,
	const struct tcp_wire *tcp,
	size_t header_length,
	uint64_t now)
{
	struct tcp_pending *entry;
	const uint8_t *block;
	uint32_t left;
	uint32_t right;
	uint32_t low;
	uint32_t high;
	uint32_t edges[TCP_SACK_BLOCKS_MAX][2];
	uint32_t now_us;
	unsigned blocks;
	unsigned index;
	unsigned count;
	unsigned sent;
	unsigned position;
	int newly;
	int have_now_us;
	int empty;
	int below;
	int above;
	int held;
	int starts_inside;
	int ends_inside;
	int resend_held;
	uint16_t latest;

	/* The SACK option's blocks; none: the acknowledgement says nothing of held segments. */
	block = tcp_sack_option(tcp, header_length, &blocks);
	if (block == NULL)
		return -1;

	/* Reads and cuts the blocks first, so that the segments can then be taken in sequence order. */
	low = endpoint->tcp.send_unacknowledged;
	high = endpoint->tcp.send_max;
	sent = tcp_sent_count_locked(endpoint);
	newly = 0;
	now_us = 0;
	have_now_us = 0;
	resend_held = 0;
	latest = 0;
	count = 0;
	for (index = 0; index < blocks && count < TCP_SACK_BLOCKS_MAX; index++) {
		left = wire_get32(block + 8U * index);
		right = wire_get32(block + 4U + 8U * index);

		/* A block whose edges are out of order says nothing. */
		empty = tcp_sequence_at_or_before(right, left);
		if (empty)
			continue;

		/* Cuts the block to what is outstanding: not below the acknowledgement, not above the most sent. */
		below = tcp_sequence_before(left, low);
		if (below)
			left = low;

		/* Cuts the block's right edge to the most sent. */
		above = tcp_sequence_before(high, right);
		if (above)
			right = high;

		/* A block wholly outside what is outstanding is empty by now. */
		empty = tcp_sequence_at_or_before(right, left);
		if (empty)
			continue;

		/* Keeps the cut block. */
		edges[count][0] = left;
		edges[count][1] = right;
		count++;
	}

	/*
	 * The segments are taken from the lowest, whatever the order the
	 * blocks came in, so that what RACK learns within one
	 * acknowledgement is in ascending order of the segments' end
	 * (RFC 8985 section 6.2, step 3).  Procedure referenced: Linux 7.2
	 * net/ipv4/tcp_input.c (tcp_sacktag_write_queue, which sorts the
	 * blocks and tags the write queue in sequence order).
	 */
	for (position = 0; count != 0 && position < sent; position++) {
		entry = &endpoint->tcp.send_queue[tcp_send_slot(endpoint, position)];

		/* A segment already marked, or one that carries no data, is passed by. */
		if (entry->sacked != 0 || entry->length == 0)
			continue;

		/* Only a segment that lies wholly within one block is held. */
		held = 0;
		for (index = 0; !held && index < count; index++) {
			starts_inside = tcp_sequence_at_or_before(edges[index][0], entry->sequence);
			ends_inside = tcp_sequence_at_or_before(entry->sequence + entry->length, edges[index][1]);
			if (starts_inside && ends_inside)
				held = 1;
		}
		if (!held)
			continue;

		/* Marks the segment as held by the peer, delivered for RACK and the rate estimation. */
		if (!have_now_us) {
			now_us = tcp_now_us();
			have_now_us = 1;
		}
		entry->sacked = 1;
		endpoint->tcp.sacked_bytes += entry->length;
		newly++;
		tcp_rack_note_delivered_locked(endpoint, entry);
		tcp_rate_delivered_locked(endpoint, entry, now_us);

		/* A short segment the peer holds is no longer one Nagle's algorithm waits on. */
		if (endpoint->tcp.send_small_outstanding != 0 &&
		    endpoint->tcp.send_small_end == entry->sequence + entry->advance)
			endpoint->tcp.send_small_outstanding = 0;

		/* The latest resend the peer now reports held. */
		if (entry->resent != 0 &&
		    (!resend_held ||
		     (int16_t)(entry->resend_order - latest) > 0)) {
			latest = entry->resend_order;
			resend_held = 1;
		}
	}

	/*
	 * A resend not held while a later one is was lost as well (as Linux
	 * finds lost retransmissions): it is a hole again, which the SACK
	 * resends take.  A FIN alone is none; the oldest goes by the timer.
	 */
	for (position = 0; resend_held && position < sent; position++) {
		entry = &endpoint->tcp.send_queue[tcp_send_slot(endpoint, position)];

		/* Only a resend that is not held while a later one is was lost. */
		if (entry->sacked != 0 ||
		    entry->resent == 0 ||
		    (int16_t)(latest - entry->resend_order) <= 0)
			continue;

		/* Lets the segment go again. */
		entry->resent = 0;

		/* A data segment is a hole again; a FIN alone, the oldest, goes by the timer at once. */
		if (entry->length != 0) {
			entry->lost = 1;
		} else if (position == 0) {
			endpoint->tcp.retransmit_deadline = now;
			endpoint->tcp.retransmit_immediate = TCP_IMMEDIATE_LOSS;
			endpoint->tcp.counters.immediate_resends++;
		}
	}

	/* Succeeded: the count newly marked. */
	return newly;
}

/*
 * Takes the resend marks off every segment in the ring, and with sacked
 * the SACK marks too.  A segment resent and still in flight is an ordinary
 * one again, so its loss mark goes with the resend mark and the loss
 * detection may find it again; one marked lost and not yet resent keeps
 * its mark, and starts the next recovery (tcp_rack_detect_locked).  The
 * caller holds the socket lock.
 */
static void
tcp_sack_clear_locked(
	struct tcp_endpoint *endpoint,
	int sacked)
{
	struct tcp_pending *entry;
	unsigned position;

	/* No hole waits without the marks. */
	endpoint->tcp.resend_waits = 0;

	/* Each entry in the ring. */
	for (position = 0; position < endpoint->tcp.send_count; position++) {
		entry = &endpoint->tcp.send_queue[tcp_send_slot(endpoint, position)];

		/* A resend in flight is judged afresh. */
		if (entry->resent != 0)
			entry->lost = 0;
		entry->resent = 0;

		/* The SACK mark and the loss mark go too when asked. */
		if (sacked) {
			entry->sacked = 0;
			entry->lost = 0;
		}
	}

	/*
	 * No SACKed bytes are left with the marks, and RACK.fack, the
	 * highest end delivered, no longer counts what those marks said was
	 * delivered: it falls back to the acknowledgement (RFC 8985 section
	 * 6.2, step 3, "newly acknowledged").  The times RACK kept stay.
	 * Procedure referenced: Linux 7.2 net/ipv4/tcp_input.c
	 * (tcp_highest_sack_reset).
	 */
	if (sacked) {
		endpoint->tcp.sacked_bytes = 0;
		endpoint->tcp.rack_fack = endpoint->tcp.send_unacknowledged;
	}
}

/*
 * Tells whether a ring entry is a hole: data marked lost that the peer does
 * not hold and that was not resent again in this recovery.  A FIN alone is
 * never one; the timer sends it.
 */
static int
tcp_entry_is_hole(
	const struct tcp_pending *entry)
{
	/* A FIN alone is no hole. */
	if (entry->length == 0)
		return 0;

	/* Only one marked lost, neither resent nor held. */
	if (entry->lost == 0 || entry->resent != 0 || entry->sacked != 0)
		return 0;

	/* Succeeded: it is to go again. */
	return 1;
}

/*
 * Counts what is in the network (SetPipe, RFC 6675 section 4: each segment
 * sent that is neither held nor lost once, and a resend once more) and finds
 * the lowest hole, in one pass from the highest segment down.  With RACK off
 * it marks lost on the way the segments IsLost finds, with more than
 * (DupThresh - 1) segments' bytes held above them; with RACK on only its
 * marks count (RFC 8985 section 9.2).  Reports the bytes in the network,
 * and gives in lowest the position of the lowest hole, or the number of
 * segments sent when there is none.  The caller holds the socket lock.
 */
static uint32_t
tcp_sack_survey_locked(
	struct tcp_endpoint *endpoint,
	unsigned *lowest)
{
	struct tcp_pending *entry;
	uint32_t pipe;
	uint32_t held_above;
	uint32_t threshold;
	uint32_t segment_size;
	unsigned position;
	unsigned sent;
	int hole;

	/* Nothing counted and no hole found yet. */
	sent = tcp_sent_count_locked(endpoint);
	segment_size = tcp_segment_size_locked(endpoint);
	threshold = (TCP_DUPLICATE_ACKS_FAST - 1U) * segment_size;
	held_above = 0;
	pipe = 0;
	*lowest = sent;

	/* Each segment sent, from the highest down. */
	position = sent;
	while (position > 0) {
		position--;
		entry = &endpoint->tcp.send_queue[tcp_send_slot(endpoint, position)];

		/* One the peer holds is not in the network, and counts above those below it. */
		if (entry->sacked != 0) {
			held_above += entry->length;
			continue;
		}

		/* IsLost, when RACK does not mark. */
		if (tcp_rack_enabled == 0 && entry->length != 0 && held_above > threshold)
			entry->lost = 1;

		/* A segment not lost is in the network once. */
		if (entry->lost == 0)
			pipe += entry->advance;

		/* A resend is in the network once more. */
		if (entry->resent != 0)
			pipe += entry->advance;

		/* The lowest of the holes is the next to go. */
		hole = tcp_entry_is_hole(entry);
		if (hole)
			*lowest = position;
	}

	/* Succeeded: the bytes in the network. */
	return pipe;
}

/*
 * Resends, within a fast recovery or the recovery a timeout started, the
 * holes: the segments marked lost that the peer does not hold and that were
 * not resent in this recovery, lowest first (RFC 6675 section 5, NextSeg's
 * first rule), while what is in the network (SetPipe) leaves room in the
 * congestion window.  The oldest segment goes whatever the window allows
 * (step (4.3)), from SND.UNA, and starts the retransmission timeout afresh
 * once the device has taken it; with nothing in the network one goes too.
 * A hole the device or the pool refuses, or that pacing or TCP Small Queues
 * hold back (the oldest excepted), waits for the output retry.
 * resend_waits says whether new data waits for the holes
 * (tcp_lost_hole_waits_locked); with none left, a pass is asked for what
 * waits unsent.
 *
 * A resend holds a reference on the segment's copy while the socket lock is
 * released, so an acknowledgement that retires it meanwhile does not free
 * it.  Only the network worker calls this, and there is one worker: the
 * bytes in the network are counted once and kept while the lock is
 * released, which a second caller would make wrong.  The caller holds no
 * lock.
 */
static void
tcp_sack_resend(
	struct tcp_endpoint *endpoint)
{
	struct socket *socket = &endpoint->tcp.inet.socket;
	struct tcp_pending *entry;
	struct packet_buf *copy;
	const uint8_t *payload;
	unsigned long irq;
	unsigned position;
	unsigned sent;
	unsigned index;
	uint32_t pipe;
	uint32_t unacknowledged;
	uint32_t sequence;
	uint32_t skip;
	uint32_t window_end;
	uint32_t now_us;
	uint32_t wait_us;
	uint64_t timeout;
	uint16_t length;
	uint8_t flags;
	enum tcp_refusal refusal;
	int counted;
	int progressed;
	int hole;
	int before;
	int held;
	int retries;
	int ask;
	int error;
	size_t taken;

	/* Nothing is counted yet, nothing has gone, and no pass is wanted. */
	counted = 0;
	progressed = 0;
	ask = 0;
	pipe = 0;
	position = 0;
	unacknowledged = 0;

	/* Resends one hole at a time, each chosen with the lock held. */
	irq = spin_lock_irqsave(&socket->lock);

	for (;;) {
		/* Only within a recovery with SACK: otherwise no hole waits. */
		if (endpoint->tcp.sack_on == 0 || endpoint->tcp.recovery == 0) {
			endpoint->tcp.resend_waits = 0;
			break;
		}

		/* A refused tail goes before any hole; the output retry sends it and comes back here. */
		if (endpoint->tcp.send_owed != 0) {
			endpoint->tcp.resend_waits = TCP_RESEND_WAITS_DEVICE;
			break;
		}

		/* The first time, counts what is in the network and finds the lowest hole. */
		if (!counted) {
			pipe = tcp_sack_survey_locked(endpoint, &position);
			unacknowledged = endpoint->tcp.send_unacknowledged;
			counted = 1;
		}

		/* An acknowledgement taken while the lock was released moved the ring: the search starts over. */
		if (unacknowledged != endpoint->tcp.send_unacknowledged) {
			unacknowledged = endpoint->tcp.send_unacknowledged;
			position = 0;
		}

		/* The next hole from where the last one was. */
		sent = tcp_sent_count_locked(endpoint);
		for (; position < sent; position++) {
			entry = &endpoint->tcp.send_queue[tcp_send_slot(endpoint, position)];
			hole = tcp_entry_is_hole(entry);
			if (hole)
				break;
		}

		/* With none left, new data may go, and a pass is asked for what waits unsent unless one is due already. */
		if (position >= sent) {
			endpoint->tcp.resend_waits = 0;
			if (endpoint->tcp.send_unsent != 0 && endpoint->tcp.output_retry_deadline == 0) {
				endpoint->tcp.output_retry_on_pass = 1;
				endpoint->tcp.output_retry_deadline = sched_ticks();
				ask = 1;
			}
			break;
		}

		/* Only the oldest goes past the window, or one with nothing in the network. */
		entry = &endpoint->tcp.send_queue[tcp_send_slot(endpoint, position)];
		if (position != 0 && pipe != 0 && (uint64_t)pipe + entry->length > endpoint->tcp.cwnd) {
			endpoint->tcp.resend_waits = TCP_RESEND_WAITS_WINDOW;
			break;
		}

		/* Pacing holds a resend back as it holds new data; the oldest does not wait. */
		if (position != 0 && endpoint->tcp.pace_set != 0) {
			now_us = tcp_now_us();
			wait_us = tcp_pace_wait_us_locked(endpoint, now_us);
			if (wait_us != 0) {
				tcp_pace_hold_locked(endpoint, wait_us, sched_ticks());
				endpoint->tcp.resend_waits = TCP_RESEND_WAITS_DEVICE;
				break;
			}
		}

		/* So do TCP Small Queues, at twice the limit of new data. */
		if (position != 0) {
			held = tcp_tsq_holds_locked(endpoint, 1);
			if (held) {
				tcp_tsq_hold_locked(endpoint, sched_ticks());
				endpoint->tcp.resend_waits = TCP_RESEND_WAITS_DEVICE;
				break;
			}
		}

		/* Only what SND.UNA has not passed goes: a part of the oldest may be acknowledged. */
		skip = 0;
		before = tcp_sequence_before(entry->sequence, endpoint->tcp.send_unacknowledged);
		if (before) {
			skip = endpoint->tcp.send_unacknowledged - entry->sequence;
			if (skip >= entry->length)
				skip = 0;
		}

		/* The oldest, into a window that cannot take it, probes the window as the timer's resend does. */
		entry->probe = 0;
		window_end = entry->sequence + entry->advance - endpoint->tcp.send_unacknowledged;
		if (position == 0 && window_end > (uint32_t)endpoint->tcp.peer_window)
			entry->probe = 1;

		/* Taken for the resend: marked, its timing stopped (Karn), noted for the Eifel detection. */
		entry->resent = 1;
		entry->owed_offset = 0;
		entry->resend_order = endpoint->tcp.resend_serial++;
		tcp_eifel_resend_locked(endpoint, entry->sequence + entry->advance);
		entry->retransmitted = 1;
		entry->sent_us = tcp_now_us();
		entry->tx_order = ++endpoint->tcp.send_order;
		tcp_rate_sent_locked(endpoint, entry);
		pipe += entry->advance;

		/* Its copy held while the lock is released. */
		copy = entry->packet;
		packet_buf_ref(copy);
		payload = copy->storage + entry->payload_offset + skip;
		sequence = entry->sequence;
		length = (uint16_t)(entry->length - skip);
		flags = entry->flags;

		spin_unlock_irqrestore(&socket->lock, irq);

		/* Resends it, cut to the segment size. */
		error = tcp_send_segment_cut(endpoint, sequence + skip, flags, payload, length, TCP_OUTPUT_RETRIED, &taken);
		refusal = tcp_refusal_of(error);
		retries = tcp_refusal_retries(refusal);

		irq = spin_lock_irqsave(&socket->lock);

		/* The first piece went and a later one was refused: the resend happened, and the rest is owed. */
		if (error != 0 && taken != 0) {
			if (retries)
				tcp_owe_tail_locked(endpoint, sequence + skip + (uint32_t)taken, refusal, sched_ticks());
			error = 0;
			retries = 0;
		}

		/* A resend that went is counted, by PRR and for the undo too. */
		if (error == 0) {
			progressed = 1;
			endpoint->tcp.counters.retransmit_segments++;
			endpoint->tcp.counters.retransmit_bytes += length;
			endpoint->tcp.counters.immediate_resends++;
			tcp_recovery_resent_locked(endpoint, length);
		}

		/* The oldest, taken by the device or lost on the way, waits the timeout afresh; a refused one keeps it. */
		sent = tcp_sent_count_locked(endpoint);
		if (!retries &&
		    endpoint->tcp.recovery != 0 &&
		    sent != 0 &&
		    endpoint->tcp.send_queue[endpoint->tcp.send_first].sequence == sequence) {
			timeout = tcp_backoff_timeout(tcp_rto_locked(endpoint), endpoint->tcp.rto_backoff);
			endpoint->tcp.retransmit_deadline = sched_ticks() + timeout;
			endpoint->tcp.retransmit_immediate = 0;
			endpoint->tcp.retransmit_refused = 0;
			endpoint->tcp.retransmit_serial++;
		}

		/* A refused one is a hole again, and waits for the output retry. */
		if (retries) {
			for (index = 0; index < sent; index++) {
				entry = &endpoint->tcp.send_queue[tcp_send_slot(endpoint, index)];
				if (entry->sequence == sequence)
					entry->resent = 0;
			}
			endpoint->tcp.resend_waits = TCP_RESEND_WAITS_DEVICE;
			tcp_output_refused_locked(endpoint, refusal, progressed, sched_ticks());
		} else if (error != 0) {
			/* One that failed is as lost on the wire: the next acknowledgement or the timeout goes on. */
			endpoint->tcp.resend_waits = TCP_RESEND_WAITS_WINDOW;
		}

		/* A refused or failed resend ends the round. */
		if (error != 0) {
			spin_unlock_irqrestore(&socket->lock, irq);
			packet_buf_free(copy);
			return;
		}

		spin_unlock_irqrestore(&socket->lock, irq);
		packet_buf_free(copy);
		irq = spin_lock_irqsave(&socket->lock);
	}

	spin_unlock_irqrestore(&socket->lock, irq);

	/* The pass that sends what waits unsent. */
	if (ask)
		tcp_timer_pass_request();
}

/*
 * Reports the window a segment other than a SYN advertises, in bytes:
 * its window field shifted by the peer's scale once both ends offered it.
 * The caller holds the socket lock.
 */
static uint32_t
tcp_segment_window_locked(
	const struct tcp_endpoint *endpoint,
	const struct tcp_wire *tcp)
{
	uint32_t window;

	/* The field, unscaled without the option. */
	window = wire_get16(tcp->window);
	if (endpoint->tcp.wscale_on != 0)
		window <<= endpoint->tcp.peer_wscale;

	/* Succeeded: the window in bytes. */
	return window;
}

/*
 * Settles the local address of a connection about to send its SYN, as
 * the SYN's own route lookup would, so the initial sequence number is
 * hashed from the address the connection then keeps.  A socket bound to
 * an address keeps that one.  Without a route the address stays
 * unspecified, and the SYN then fails the same way.  Called without the
 * socket lock, which the route lookup must not be taken under.
 */
static void
tcp_connect_source(
	struct tcp_endpoint *endpoint)
{
	struct net_device *device;
	struct in6_addr source6;
	uint32_t source;
	int ipv6;
	int error;

	/* Looks up the way to the peer, which records the source it takes. */
	ipv6 = inet_socket_speaks_ipv6(&endpoint->tcp.inet);
	if (ipv6) {
		error = tcp6_route(endpoint, &device, &source6);
		if (error == 0 && device != NULL)
			net_device_release(device);
	} else {
		error = tcp_route(endpoint, &device, &source);
		if (error == 0)
			net_device_release(device);
	}
}

/*
 * Gives the initial congestion window for a segment size (RFC 6928): ten
 * segments, but no more than 14600 bytes unless two segments are larger.
 */
static uint32_t
tcp_initial_window(
	uint32_t mss)
{
	uint32_t window;

	/* Ten segments, within 14600 bytes. */
	window = TCP_INITIAL_WINDOW_SEGMENTS * mss;
	if (window > TCP_INITIAL_WINDOW_BYTES)
		window = TCP_INITIAL_WINDOW_BYTES;

	/* At least two segments. */
	if (window < 2U * mss)
		window = 2U * mss;

	/* Succeeded: the window. */
	return window;
}

/*
 * Sets up what an established connection sends with: the segment size,
 * the smaller of the peer's offer (offered_mss; 0 for none) and what the
 * route's interface carries, and the congestion window it starts with
 * (RFC 6928).  Called without the socket lock, which the route lookup
 * must not be taken under.
 */
static void
tcp_start_sending(
	struct tcp_endpoint *endpoint,
	uint32_t offered_mss)
{
	struct net_device *device;
	struct in6_addr source6;
	unsigned long irq;
	uint32_t source;
	uint32_t limit;
	uint32_t mss;
	uint32_t window;
	int ipv6;
	int error;

	/* What the route's interface carries, no more than one packet holds (a standard one without a route). */
	limit = TCP_SEGMENT_MAX;
	ipv6 = inet_socket_speaks_ipv6(&endpoint->tcp.inet);
	if (ipv6) {
		error = tcp6_route(endpoint, &device, &source6);
		if (error == 0) {
			limit = tcp_path_mss(endpoint, device, 1);
			if (device != NULL)
				net_device_release(device);
		}
	} else {
		error = tcp_route(endpoint, &device, &source);
		if (error == 0) {
			limit = tcp_path_mss(endpoint, device, 0);
			net_device_release(device);
		}
	}

	/* The peer's offer, or the size every peer takes without one. */
	mss = offered_mss;
	if (mss == 0) {
		if (ipv6)
			mss = TCP_DEFAULT_MSS6;
		else
			mss = TCP_DEFAULT_MSS;
	}

	/* No larger than the path carries. */
	if (mss > limit)
		mss = limit;

	/*
	 * No smaller than TCP_SEND_MSS_MIN, whatever the peer offered: a tiny
	 * offer would have every write cut into a packet a few bytes long.
	 */
	if (mss < TCP_SEND_MSS_MIN)
		mss = TCP_SEND_MSS_MIN;

	/* Published under the lock, before the writers send. */
	irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

	/*
	 * The timestamps option every segment then carries takes its twelve
	 * bytes from the payload (RFC 7323 section 3.2: the MSS counts no
	 * options), as Linux's tcp_current_mss.
	 */
	if (endpoint->tcp.ts_on != 0 && mss > TCP_TIMESTAMP_BYTES + TCP_TIMESTAMP_BYTES)
		mss -= TCP_TIMESTAMP_BYTES;

	/* The initial window for that segment size (RFC 6928). */
	window = tcp_initial_window(mss);

	endpoint->tcp.peer_mss = offered_mss;
	endpoint->tcp.send_mss = mss;
	endpoint->tcp.cwnd = window;
	endpoint->tcp.ssthresh = UINT32_MAX;
	endpoint->tcp.cwnd_acked = 0;

	/* The window's use is measured from the start of the sending. */
	tcp_cwnd_usage_reset_locked(endpoint);

	/* HyStart++ watches the first slow start; nothing went yet, and the pacing has no rate. */
	tcp_hystart_reset_locked(endpoint);
	endpoint->tcp.last_send_ticks = 0;
	endpoint->tcp.pace_set = 0;

	/* BBR starts its model from the initial window. */
	if (endpoint->tcp.cc == TCP_CC_BBR)
		tcp_bbr_start_locked(endpoint);

	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);
}

/*
 * Reports the largest segment payload a device carries: its MTU less the
 * IP and TCP headers, within the frame a packet holds for it
 * (net_device_frame_max) and the storage of the packet class that frame
 * takes.  A peer that is this host's own (local) goes round the loopback,
 * whose frames stay in standard packets.
 */
static uint32_t
tcp_device_mss(
	const struct net_device *device,
	int ipv6,
	int local)
{
	uint32_t headers;
	uint32_t limit;
	size_t frame;

	/* A standard packet's segment, unless the device's frames need jumbo ones. */
	if (ipv6)
		headers = TCP_HEADERS6;
	else
		headers = TCP_HEADERS;
	limit = TCP_SEGMENT_MAX;
	if (local || device == NULL)
		return limit;
	frame = net_device_frame_max(device);
	if (frame > PACKET_BUF_STORAGE_SIZE - PACKET_BUF_DEFAULT_HEADROOM)
		limit = TCP_SEGMENT_MAX_JUMBO;

	/* Within the frame, past the link header, and within the MTU. */
	if (frame > 14U + headers && frame - 14U - headers < limit)
		limit = (uint32_t)(frame - 14U - headers);
	if (device->mtu > headers && device->mtu - headers < limit)
		limit = device->mtu - headers;

	/* Succeeded: the device's segment size. */
	return limit;
}

/*
 * Reports the segment size of the way to the connection's peer through
 * device (over IPv6 NULL is the route's): tcp_device_mss, over IPv6 no
 * more than the path MTU less the headers (Packet Too Big lowers it), and
 * over IPv4 TCP_GATEWAY_MSS at most through a gateway and no more than the
 * path MTU a fragmentation needed reported; and never more than
 * TCP_MAXSEG's cap.  Called without the socket lock, which the route
 * lookups must not be taken under.
 */
static uint32_t
tcp_path_mss(
	struct tcp_endpoint *endpoint,
	struct net_device *device,
	int ipv6)
{
	unsigned user_mss;
	uint32_t limit;

	/* The path to the peer, within TCP_MAXSEG. */
	user_mss = atomic_load_acquire(&endpoint->tcp.user_mss);
	limit = tcp_path_mss_to(device, ipv6, endpoint->tcp.inet.remote_address, &endpoint->tcp.inet.remote6, user_mss);

	/* Succeeded: the path's segment size. */
	return limit;
}

/*
 * Gives the largest payload a segment to a peer carries, through the
 * device that reaches it: the device's, Ethernet's through an IPv4
 * gateway, the path's MTU, and no more than user_mss (TCP_MAXSEG; 0:
 * none).  A listener's SYN cookie, which has no connection yet, takes it
 * from the segment's addresses.
 */
static uint32_t
tcp_path_mss_to(
	struct net_device *device,
	int ipv6,
	uint32_t remote,
	const struct in6_addr *remote6,
	unsigned user_mss)
{
	struct net_route route;
	struct in6_addr chosen;
	unsigned path_mtu;
	uint32_t limit;
	int gateway;
	int local;
	int error;

	/* Over IPv6: the device's, and the path's. */
	if (ipv6) {
		local = in6_is_loopback(remote6) || ipv6_address_is_local(remote6);
		limit = tcp_device_mss(device, 1, local);
		if (device == NULL && !local)
			limit = TCP_SEGMENT_MAX_JUMBO;
		path_mtu = 0;
		error = ipv6_route_source(device, remote6, &chosen, &path_mtu);
		if (error == 0 && path_mtu > TCP_HEADERS6 && path_mtu - TCP_HEADERS6 < limit)
			limit = path_mtu - TCP_HEADERS6;
	} else {
		/* Over IPv4: the device's, Ethernet's through a gateway, and the path's. */
		local = inet_address_is_local(remote);
		limit = tcp_device_mss(device, 0, local);
		if (!local && limit > TCP_GATEWAY_MSS) {
			gateway = 0;
			error = route_lookup_ref(remote, &route);
			if (error == 0) {
				gateway = route.gateway != 0;
				route_release(&route);
			}

			/* A peer through a gateway gets the size every router passes. */
			if (gateway)
				limit = TCP_GATEWAY_MSS;
		}

		/* A peer off this machine may be behind a smaller path MTU, which ICMP reports. */
		if (!local) {
			path_mtu = icmp_path_mtu(remote, limit + TCP_HEADERS);
			if (path_mtu > TCP_HEADERS && path_mtu - TCP_HEADERS < limit)
				limit = path_mtu - TCP_HEADERS;
		}
	}

	/* No more than TCP_MAXSEG lets it be. */
	if (user_mss != 0 && user_mss < limit)
		limit = user_mss;

	/* Succeeded: the path's segment size. */
	return limit;
}

/* Reports whether a ring's copy is a jumbo packet. */
static int
tcp_copy_is_jumbo(
	const struct packet_buf *packet)
{
	/* A packet larger than a standard one's storage. */
	return packet != NULL && packet->capacity > PACKET_BUF_STORAGE_SIZE;
}

/*
 * Reports the segment size this end's SYN offered, which the receive
 * window counts in, or the family's default before one went.
 */
static uint32_t
tcp_receive_mss(
	const struct tcp_endpoint *endpoint)
{
	int ipv6;

	/* Offered. */
	if (endpoint->tcp.receive_mss != 0)
		return endpoint->tcp.receive_mss;

	/* Not yet: the default of the connection's family. */
	ipv6 = inet_socket_speaks_ipv6(&endpoint->tcp.inet);
	if (ipv6)
		return TCP_RECEIVE_MSS6;

	/* Succeeded: the IPv4 default. */
	return TCP_RECEIVE_MSS;
}

/*
 * Gives the most a peer's segment carries: the segment size this end's
 * SYN offered, less the timestamps option when the connection uses it
 * (RFC 9293 section 3.7.1: the option's value leaves the options out).
 */
static uint32_t
tcp_receive_segment_ceiling(
	const struct tcp_endpoint *endpoint)
{
	uint32_t ceiling;

	/* What the SYN offered. */
	ceiling = tcp_receive_mss(endpoint);

	/* Less the timestamps option each segment then carries. */
	if (endpoint->tcp.ts_on != 0 && ceiling > 2U * TCP_TIMESTAMP_BYTES)
		ceiling -= TCP_TIMESTAMP_BYTES;
	return ceiling;
}

/*
 * Gives the segment the peer really sends, which the receiver's silly
 * window avoidance steps by (RFC 9293 section 3.8.6.2.2, measured from
 * what the peer sends as Linux does): the measured size, or before any
 * was measured the smaller of the ceiling and TCP_DEFAULT_MSS.  Read
 * without the socket lock, as the window.
 *
 * Procedure referenced: Linux 7.2 net/ipv4/tcp_input.c
 * (tcp_initialize_rcv_mss: the estimate starts no higher than the default
 * segment size).
 */
static uint32_t
tcp_receive_segment(
	const struct tcp_endpoint *endpoint)
{
	uint32_t ceiling;
	uint32_t segment;

	/* Never more than the peer can send. */
	ceiling = tcp_receive_segment_ceiling(endpoint);

	/* Not measured yet: low, so that a wrong guess only weakens the avoidance. */
	segment = endpoint->tcp.receive_segment;
	if (segment == 0)
		segment = TCP_DEFAULT_MSS;
	if (segment > ceiling)
		segment = ceiling;
	return segment;
}

/*
 * Takes a data segment's payload length into the measurement: a larger
 * one raises it (up to the ceiling) at once; a smaller one lowers it only
 * when two in a row without PSH or FIN have the same length of at least
 * TCP_DEFAULT_MSS (a path that now carries less).  The caller holds the
 * socket lock.
 *
 * Procedure referenced: Linux 7.2 net/ipv4/tcp_input.c
 * (tcp_measure_rcv_mss: raise at once to a larger segment, lower only on
 * two equal segments in a row without PSH).
 */
static void
tcp_receive_segment_note_locked(
	struct tcp_endpoint *endpoint,
	uint32_t length,
	uint8_t flags)
{
	uint32_t ceiling;

	/* No payload says nothing. */
	if (length == 0)
		return;

	/* A larger segment raises it at once, as far as the peer can send. */
	ceiling = tcp_receive_segment_ceiling(endpoint);
	if (length >= tcp_receive_segment(endpoint))
		endpoint->tcp.receive_segment = length < ceiling ? length : ceiling;
	else if (length == endpoint->tcp.receive_segment_last &&
	    (flags & (TCP_PSH | TCP_FIN)) == 0 &&
	    length >= TCP_DEFAULT_MSS)
		endpoint->tcp.receive_segment = length;

	/* The next segment is compared with this one. */
	endpoint->tcp.receive_segment_last = length;
}

/*
 * Reports the connection's segment size, or the default for a peer that
 * offered none while it is not yet set.  The caller holds the socket lock.
 */
static uint32_t
tcp_segment_size_locked(
	const struct tcp_endpoint *endpoint)
{
	/* Not set before the connection is established. */
	if (endpoint->tcp.send_mss == 0)
		return TCP_DEFAULT_MSS;

	/* Succeeded: the size set at establishment. */
	return endpoint->tcp.send_mss;
}

/*
 * Reports the peer's window as the sending is held to it: the window it
 * last advertised, or one segment while it is closed or not known.  The
 * caller holds the socket lock.
 */
static uint32_t
tcp_peer_limit_locked(
	const struct tcp_endpoint *endpoint)
{
	uint32_t limit;

	/* The peer's window, one segment when it is closed or not known. */
	limit = endpoint->tcp.peer_window;
	if (limit == 0)
		limit = tcp_segment_size_locked(endpoint);

	/* Succeeded: the window. */
	return limit;
}

/*
 * Reports how much may be in flight: the peer's window (an unknown or
 * closed one lets one segment go) and the congestion window, whichever is
 * smaller.  The caller holds the socket lock.
 */
static uint32_t
tcp_send_limit_locked(
	const struct tcp_endpoint *endpoint)
{
	uint32_t limit;

	/* The peer's window, one segment when it is closed or not known. */
	limit = tcp_peer_limit_locked(endpoint);

	/* The congestion window, once the connection has one. */
	if (endpoint->tcp.cwnd != 0 && endpoint->tcp.cwnd < limit)
		limit = endpoint->tcp.cwnd;

	/* Succeeded: the smaller limit. */
	return limit;
}

/*
 * Tells whether new data is to wait for holes of this recovery with SACK
 * that are not yet resent (RFC 6675's NextSeg resends lost segments before
 * new data).  tcp_sack_resend says so in resend_waits, and an
 * acknowledgement or RACK's timer sets it before that runs.  The caller
 * holds the socket lock.
 */
static int
tcp_lost_hole_waits_locked(
	const struct tcp_endpoint *endpoint)
{
	/* Only a recovery with SACK holds new data back. */
	if (endpoint->tcp.sack_on == 0 || endpoint->tcp.recovery == 0)
		return 0;

	/* No hole waits. */
	if (endpoint->tcp.resend_waits == 0)
		return 0;

	/* Succeeded: new data waits. */
	return 1;
}

/*
 * Tells whether holes of a recovery wait for a device or the pool, pacing
 * or TCP Small Queues, so that the output retry is to resend them.  The
 * caller holds the socket lock.
 */
static int
tcp_resend_device_waits_locked(
	const struct tcp_endpoint *endpoint)
{
	/* Only within a recovery. */
	if (endpoint->tcp.recovery == 0)
		return 0;

	/* Not while they wait for the window, or for nothing. */
	if (endpoint->tcp.resend_waits != TCP_RESEND_WAITS_DEVICE)
		return 0;

	/* Succeeded: the output retry is to resend them. */
	return 1;
}

/*
 * Tells whether a data segment of length bytes may be queued: always with
 * nothing in flight; else within the peer's window with everything after
 * SND.UNA, and within the congestion window by the measure the sending is
 * held to (tcp_unsent_fits_cwnd_locked), and only while no hole of a
 * recovery waits for its resend.  While PRR reduces the window that measure
 * is what is in the network (prr_pipe) and what is queued but not sent;
 * otherwise it is what was queued after SND.UNA.  A recovery so lets new
 * data go as PRR allows once the holes are resent, and a resend lost again
 * is found by what goes after it rather than by the timeout.  The caller
 * holds the socket lock.
 *
 * RFC 6675 section 4 (NextSeg: rule 1, a lost hole, before rule 2, new
 * data), RFC 6937 (sndcnt counts new data and resends alike), RFC 8985
 * section 6.2 (a resend lost again is found by segments sent after it).
 * Procedure referenced: Linux 7.2 net/ipv4/tcp_output.c (tcp_cwnd_test,
 * against tcp_packets_in_flight of include/net/tcp.h, which leaves SACKed
 * and lost segments out) and net/ipv4/tcp_input.c (tcp_xmit_recovery: the
 * lost segments go before new data).
 */
static int
tcp_send_room_locked(
	const struct tcp_endpoint *endpoint,
	size_t length)
{
	uint32_t in_flight;
	uint32_t limit;
	uint32_t unsent;
	int waits;

	/* One segment may always go. */
	in_flight = tcp_in_flight(endpoint);
	if (in_flight == 0)
		return 1;

	/* The holes of a recovery go before new data. */
	waits = tcp_lost_hole_waits_locked(endpoint);
	if (waits)
		return 0;

	/* While PRR reduces the window, as the sending measures it. */
	if (endpoint->tcp.prr_on != 0) {
		/* The peer's window counts everything after SND.UNA. */
		if ((uint64_t)in_flight + length > tcp_peer_limit_locked(endpoint))
			return 0;

		/* The congestion window counts the pipe and the entries queued and not yet sent. */
		unsent = endpoint->tcp.send_next - tcp_sent_end_locked(endpoint);
		if (endpoint->tcp.cwnd != 0 &&
		    (uint64_t)endpoint->tcp.prr_pipe + unsent + length > endpoint->tcp.cwnd)
			return 0;

		/* Succeeded: it fits. */
		return 1;
	}

	/* Others while they stay within the limit. */
	limit = tcp_send_limit_locked(endpoint);
	if ((uint64_t)in_flight + length > limit)
		return 0;

	/* Succeeded: it fits. */
	return 1;
}

/*
 * Tells whether a data segment of length bytes fits the socket's send
 * buffer with the payload the ring holds: always into a ring without
 * data, so a buffer smaller than a segment still sends.  The caller holds
 * the socket lock.
 */
static int
tcp_send_buffer_room_locked(
	const struct tcp_endpoint *endpoint,
	size_t length)
{
	size_t limit;

	/* One segment may always be queued. */
	if (endpoint->tcp.send_bytes == 0)
		return 1;

	/* Others while they stay within the buffer. */
	limit = tcp_send_buffer_locked(endpoint);
	if (endpoint->tcp.send_bytes + length > limit)
		return 0;

	/* Succeeded: it fits. */
	return 1;
}

/*
 * Reports the ring's slot of the entry at position from the oldest (no
 * further than one past the last).  The caller holds the socket lock.
 */
static unsigned
tcp_send_slot(
	const struct tcp_endpoint *endpoint,
	unsigned position)
{
	unsigned slot;

	/* Counts from the oldest entry, wrapping once at the ring's end. */
	slot = endpoint->tcp.send_first + position;
	if (slot >= endpoint->tcp.send_capacity)
		slot -= endpoint->tcp.send_capacity;

	/* The slot. */
	return slot;
}

/*
 * Tells whether a full ring should grow for a data segment of length
 * bytes: it is below the largest, the segment is held back by the ring
 * alone (the windows and the send buffer have room for it), and the send
 * buffer holds more than the ring does in full segments.  So the ring
 * grows only as far as the buffer asks, which SO_SNDBUF fixes and the
 * automatic sizing grows with the congestion window.  The caller holds the
 * socket lock.
 */
static int
tcp_send_ring_wants_locked(
	const struct tcp_endpoint *endpoint,
	size_t length)
{
	size_t holds;
	size_t buffer;
	int room;

	/* Only a full ring below the largest grows. */
	if (endpoint->tcp.send_count < endpoint->tcp.send_capacity ||
	    endpoint->tcp.send_capacity >= TCP_SEND_QUEUE_MAX)
		return 0;

	/* Not while the windows would hold the segment back anyway. */
	room = tcp_send_room_locked(endpoint, length);
	if (!room)
		return 0;

	/* Not while the send buffer would hold the segment back anyway. */
	room = tcp_send_buffer_room_locked(endpoint, length);
	if (!room)
		return 0;

	/* Only while the buffer is larger than what the ring holds in full segments. */
	holds = (size_t)endpoint->tcp.send_capacity * tcp_segment_size_locked(endpoint);
	buffer = tcp_send_buffer_locked(endpoint);
	if (holds >= buffer)
		return 0;

	/* Succeeded: the full ring grows for the segment. */
	return 1;
}

/*
 * Grows a connection's ring of queued segments, and reports whether it
 * grew (by this call or by another thread meanwhile).
 *
 * The ring doubles, up to TCP_SEND_QUEUE_MAX, but adds no more entries
 * than a share (1 / TCP_SEND_RING_POOL_SHARE) of the standard packets the
 * pool has free for held copies now: each new entry's copy is such a
 * packet, and the share leaves the rest to a second large sender, to the
 * receive queues and to what only passes through.  The larger ring is
 * allocated with no lock held; the entries move into it, oldest first,
 * under the socket lock, and the old ring is freed after.  A failed
 * allocation leaves the ring as it is.  The caller holds no lock.
 */
static int
tcp_send_ring_grow(
	struct tcp_endpoint *endpoint)
{
	struct packet_buf_pool_usage usage;
	struct tcp_pending *ring;
	struct tcp_pending *old;
	struct socket *socket;
	unsigned long irq;
	unsigned capacity;
	unsigned count;
	unsigned grown;
	unsigned spare;
	unsigned position;
	int replaced;

	/* The ring's size and use now. */
	socket = &endpoint->tcp.inet.socket;
	irq = spin_lock_irqsave(&socket->lock);

	capacity = endpoint->tcp.send_capacity;
	count = endpoint->tcp.send_count;

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Twice the size, within the largest. */
	grown = capacity * 2U;
	if (grown > TCP_SEND_QUEUE_MAX)
		grown = TCP_SEND_QUEUE_MAX;

	/* The standard packets the pool has free for held copies (the reserve kept from them is not). */
	packet_buf_pool_usage(&usage);
	spare = 0;
	if (usage.total > usage.used + PACKET_BUF_HOLD_RESERVE)
		spare = usage.total - usage.used - PACKET_BUF_HOLD_RESERVE;

	/* No more new entries than the share of them; too few for any leaves the ring as it is. */
	if (grown > count + spare / TCP_SEND_RING_POOL_SHARE)
		grown = count + spare / TCP_SEND_RING_POOL_SHARE;

	/* A ring that would not grow stays as it is. */
	if (grown <= capacity)
		return 0;

	/* The larger ring. */
	ring = kern_calloc(grown, sizeof(*ring));
	if (ring == NULL)
		return 0;

	/* Moves the entries into it from its first, unless another thread grew the ring meanwhile. */
	irq = spin_lock_irqsave(&socket->lock);

	old = NULL;
	replaced = endpoint->tcp.send_capacity == capacity;
	if (replaced) {
		for (position = 0; position < endpoint->tcp.send_count; position++)
			ring[position] = endpoint->tcp.send_queue[tcp_send_slot(endpoint, position)];

		/* Swaps the larger ring in and starts the queue at its first slot. */
		old = endpoint->tcp.send_queue;
		endpoint->tcp.send_queue = ring;
		endpoint->tcp.send_first = 0;
		endpoint->tcp.send_capacity = grown;
	}

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Frees the ring no longer used: the old one, or the new one another growth made needless. */
	if (replaced)
		kern_free(old);
	else
		kern_free(ring);

	/* The ring is larger than the caller saw. */
	return 1;
}

/*
 * Grows the send buffer with the congestion window, while its automatic
 * sizing is on: to twice the window (Linux's tcp_wmem does the same), so
 * the buffer keeps a window in flight and the next one written, up to what
 * the largest ring holds in full segments.  It never shrinks.  The size
 * grown to is kept apart from the socket's buffer (send_auto_bytes), so an
 * SO_SNDBUF set meanwhile is not overwritten.  The caller holds the socket
 * lock.
 */
static void
tcp_send_auto_locked(
	struct tcp_endpoint *endpoint)
{
	size_t wanted;
	size_t largest;

	/* Only a buffer that sizes itself, once the connection has a window. */
	if (endpoint->tcp.send_auto == 0 || endpoint->tcp.cwnd == 0)
		return;

	/* Twice the window, within what the largest ring holds. */
	wanted = (size_t)endpoint->tcp.cwnd * 2U;
	largest = (size_t)TCP_SEND_QUEUE_MAX * tcp_segment_size_locked(endpoint);
	if (wanted > largest)
		wanted = largest;

	/* Only ever larger. */
	if (wanted > endpoint->tcp.send_auto_bytes)
		endpoint->tcp.send_auto_bytes = wanted;
}

/*
 * Reports the send buffer in force: the one the socket has (the starting
 * one, or what SO_SNDBUF set), or what the automatic sizing grew it to
 * while that is on and larger.  The caller holds the socket lock.
 */
static size_t
tcp_send_buffer_locked(
	const struct tcp_endpoint *endpoint)
{
	size_t buffer;

	/* The socket's buffer, unless the automatic sizing grew past it. */
	buffer = endpoint->tcp.inet.socket.send_hiwat_bytes;
	if (endpoint->tcp.send_auto != 0 && endpoint->tcp.send_auto_bytes > buffer)
		buffer = endpoint->tcp.send_auto_bytes;

	/* The buffer. */
	return buffer;
}

/*
 * Tells whether Nagle's algorithm (RFC 9293 section 3.7.4, with
 * Minshall's change as Linux has it) holds the ring's last entry back
 * from the device: an unsent data segment shorter than the connection's
 * segment size, while a short segment sent before it is not yet
 * acknowledged and TCP_NODELAY is not set.  Full segments in flight hold
 * nothing back, so the last short piece of a transfer goes at once and
 * the acknowledgement of a full flight is never all it waits for.  It
 * goes once that short segment is acknowledged (tcp_retire_acknowledged
 * has the output retry send it), once later writes have filled it or
 * queued behind it, or once the option is set.  The caller holds the
 * socket lock.
 */
static int
tcp_nagle_holds_locked(
	const struct tcp_endpoint *endpoint)
{
	const struct tcp_pending *entry;
	unsigned slot;
	uint32_t sent_end;
	uint32_t segment_size;
	int at_or_before;

	/* Never with the option set, or with no unsent entry. */
	if (endpoint->tcp.nodelay != 0 || endpoint->tcp.send_unsent == 0)
		return 0;

	/*
	 * Never while no short segment sent is outstanding; one the device
	 * refused, unsent again, is not (it may be this entry itself).
	 */
	if (endpoint->tcp.send_small_outstanding == 0)
		return 0;
	sent_end = tcp_sent_end_locked(endpoint);
	at_or_before = tcp_sequence_at_or_before(endpoint->tcp.send_small_end, sent_end);
	if (!at_or_before)
		return 0;

	/* The last entry: a data segment shorter than a full one. */
	slot = tcp_send_slot(endpoint, endpoint->tcp.send_count - 1U);
	entry = &endpoint->tcp.send_queue[slot];
	if (entry->length == 0 || (entry->flags & (TCP_SYN | TCP_FIN)) != 0)
		return 0;
	segment_size = tcp_segment_size_locked(endpoint);
	if (entry->length >= segment_size)
		return 0;

	/* Succeeded: it waits. */
	return 1;
}

/*
 * Tells whether the first unsent entry may go within the congestion
 * window with what was sent before it: always with nothing sent
 * outstanding, a control segment, or before the connection has a window.
 * Entries were queued within the window, so this holds back only those a
 * timeout made unsent again (its go-back-N goes in slow start), a window a
 * loss cut since, or new data while holes of a recovery wait.  The caller
 * holds the socket lock.
 */
static int
tcp_unsent_fits_cwnd_locked(
	const struct tcp_endpoint *endpoint)
{
	const struct tcp_pending *entry;
	uint32_t flight;
	unsigned slot;
	int waits;

	/* Nothing waits, or no window yet. */
	if (endpoint->tcp.send_unsent == 0 || endpoint->tcp.cwnd == 0)
		return 1;

	/* The first unsent entry: a data segment. */
	slot = tcp_send_slot(endpoint, endpoint->tcp.send_count - endpoint->tcp.send_unsent);
	entry = &endpoint->tcp.send_queue[slot];
	if (entry->length == 0)
		return 1;

	/* With nothing sent outstanding one always goes, whichever window counts. */
	flight = tcp_sent_end_locked(endpoint) - endpoint->tcp.send_unacknowledged;
	if (flight == 0)
		return 1;

	/* The holes of a recovery go before new data. */
	waits = tcp_lost_hole_waits_locked(endpoint);
	if (waits)
		return 0;

	/* In a recovery with PRR, within the window with what is in the network (RFC 6937). */
	if (endpoint->tcp.prr_on != 0) {
		if ((uint64_t)endpoint->tcp.prr_pipe + entry->length <= endpoint->tcp.cwnd)
			return 1;

		/* The entry does not fit in what the pipe leaves. */
		return 0;
	}

	/* Within the window, and what Limited Transmit and F-RTO add to it, with what is in flight. */
	if ((uint64_t)flight + entry->length <=
	    (uint64_t)endpoint->tcp.cwnd + endpoint->tcp.limited_transmit + endpoint->tcp.frto_allow)
		return 1;

	/* Succeeded: it waits. */
	return 0;
}

/*
 * Reports how many bytes of a write the ring's last entry still takes in
 * place of a new segment: one never handed to the device, a data segment
 * shorter than the connection's segment size, up to that size and the
 * room after its payload in its copy; 0 when there is no such entry.  So
 * a short write that Nagle's algorithm holds, or that waits behind a
 * refused one, is filled by the next writes rather than followed by more
 * short segments.  The caller holds the socket lock.
 */
static size_t
tcp_tail_room_locked(
	const struct tcp_endpoint *endpoint)
{
	const struct tcp_pending *entry;
	unsigned slot;
	size_t room;
	size_t tailroom;
	uint32_t segment;

	/* An unsent last entry. */
	if (endpoint->tcp.send_unsent == 0)
		return 0;

	/* The last entry, as the queue holds it. */
	slot = tcp_send_slot(endpoint, endpoint->tcp.send_count - 1U);
	entry = &endpoint->tcp.send_queue[slot];

	/* Never sent, and a data segment. */
	if (entry->fresh == 0 || entry->length == 0 || (entry->flags & (TCP_SYN | TCP_FIN)) != 0)
		return 0;

	/* Short of the segment size, within its copy's room. */
	segment = tcp_segment_size_locked(endpoint);
	if (entry->length >= segment)
		return 0;
	room = segment - entry->length;
	tailroom = packet_buf_tailroom(entry->packet);
	if (room > tailroom)
		room = tailroom;

	/* Succeeded: the bytes it takes. */
	return room;
}

/*
 * Tells whether a writer waiting for room is woken now: when nothing is
 * left in flight, or when half the ring's entries, half the send buffer
 * and a quarter of the send limit are free (a low-water mark, as
 * SO_SNDLOWAT), so that a write
 * queues many segments rather than the one or two an acknowledgement
 * frees, and the system call's 64 KB pieces of a write are taken whole
 * rather than copied in for a part of them.  While PRR reduces the window
 * it wakes as soon as what the writer asks next would be taken (a full
 * segment, or what a short last entry still takes), since PRR frees about
 * one segment for each acknowledgement and the low-water mark would not be
 * reached before the recovery ends.  The caller holds the socket lock.
 */
static int
tcp_send_wake_due_locked(
	const struct tcp_endpoint *endpoint)
{
	uint32_t in_flight;
	uint32_t limit;
	size_t chunk;
	size_t tail;
	size_t buffer;
	unsigned ring_free;

	/* An empty ring always wakes. */
	if (endpoint->tcp.send_count == 0)
		return 1;

	/* While PRR reduces the window: when the writer's own test would take its next piece. */
	if (endpoint->tcp.prr_on != 0) {
		chunk = tcp_segment_size_locked(endpoint);
		tail = tcp_tail_room_locked(endpoint);
		if (tail != 0)
			chunk = tail;

		if (endpoint->tcp.send_count >= endpoint->tcp.send_capacity)
			return 0;
		if (!tcp_send_buffer_room_locked(endpoint, chunk))
			return 0;
		if (!tcp_send_room_locked(endpoint, chunk))
			return 0;

		/* Succeeded: that piece goes in. */
		return 1;
	}

	/* Too few free entries. */
	ring_free = endpoint->tcp.send_capacity - endpoint->tcp.send_count;
	if (ring_free < (endpoint->tcp.send_capacity + 1U) / 2U)
		return 0;

	/* Too little of the send buffer free. */
	buffer = tcp_send_buffer_locked(endpoint);
	if (endpoint->tcp.send_bytes > buffer / 2U)
		return 0;

	/* Too little of the limit free. */
	in_flight = tcp_in_flight(endpoint);
	limit = tcp_send_limit_locked(endpoint);
	if (in_flight < limit && limit - in_flight >= limit / 4U)
		return 1;

	/* Not yet. */
	return 0;
}

/*
 * Wakes a writer waiting for room when PRR reduces the window or a recovery
 * runs and the writer's test is met now: after the holes of a recovery were
 * resent, so that new data takes what they left, and a writer that found it
 * held back while they waited does not stay asleep.  The caller holds no
 * lock.
 */
static void
tcp_recovery_writer_wake(
	struct tcp_endpoint *endpoint)
{
	unsigned long irq;
	int wake;

	/* Whether PRR or a recovery runs and there is room, read under the lock. */
	irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);
	wake = 0;
	if (endpoint->tcp.prr_on != 0 || endpoint->tcp.recovery != 0)
		wake = tcp_send_wake_due_locked(endpoint);
	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);

	/* Wakes the writer with the lock released. */
	if (wake)
		socket_wake_send(&endpoint->tcp.inet.socket);
}

/*
 * Grows the congestion window for bytes newly acknowledged outside a
 * recovery (RFC 5681 section 3.1): in slow start by what was taken, no
 * more than two segments an acknowledgement (RFC 3465's L, for a peer that
 * acknowledges every second segment); past the threshold by one segment a
 * window's worth of acknowledged bytes.  HyStart++'s Conservative Slow
 * Start takes a quarter of slow start's growth.  Only a window the sending
 * uses grows (RFC 7661): one the peer's window, the writer or the device
 * (TCP Small Queues) keeps from being filled stays as it is, but in slow
 * start up to twice the most in flight, and its acknowledgements count
 * for nothing.  The caller holds the socket lock.
 */
static void
tcp_cwnd_grow_locked(
	struct tcp_endpoint *endpoint,
	uint32_t acked)
{
	uint32_t mss;
	uint32_t step;
	uint32_t share;
	int limited;

	/* A connection not yet sending has no window to grow; BBR sets its own at each acknowledgement. */
	if (endpoint->tcp.cwnd == 0 || endpoint->tcp.cc == TCP_CC_BBR)
		return;
	mss = tcp_segment_size_locked(endpoint);

	/*
	 * A window the sending leaves unused does not grow.  CUBIC's epoch
	 * notes from when, so that the time does not count in it (RFC 9438
	 * section 4.2).
	 *
	 * Procedure referenced:
	 * Linux 7.2 net/ipv4/tcp_cong.c (tcp_reno_cong_avoid) and
	 * net/ipv4/tcp_cubic.c (cubictcp_cong_avoid): neither grows the
	 * window unless tcp_is_cwnd_limited.
	 */
	limited = tcp_cwnd_limited_locked(endpoint);
	if (!limited) {
		/* Notes the start of the unused time once, in a running CUBIC epoch. */
		if (endpoint->tcp.cc == TCP_CC_CUBIC &&
		    endpoint->tcp.cubic_epoch_started != 0 &&
		    endpoint->tcp.cubic_limited_since_ms == 0)
			endpoint->tcp.cubic_limited_since_ms = tcp_cc_now_ms();
		return;
	}

	/* Slow start. */
	if (endpoint->tcp.cwnd < endpoint->tcp.ssthresh) {
		step = acked;
		if (step > 2U * mss)
			step = 2U * mss;

		/* Conservative Slow Start grows by a quarter of that, the remainder carried (RFC 9406 section 4.3). */
		if (endpoint->tcp.hs_state == TCP_HYSTART_CSS) {
			share = step + endpoint->tcp.hs_css_rem;
			step = share / TCP_HYSTART_CSS_GROWTH_DIVISOR;
			endpoint->tcp.hs_css_rem = share % TCP_HYSTART_CSS_GROWTH_DIVISOR;
		}

		/* The window grows unless it would pass its largest. */
		if (endpoint->tcp.cwnd <= TCP_CWND_MAX - step)
			endpoint->tcp.cwnd += step;
		return;
	}

	/* Congestion avoidance: CUBIC's window function. */
	if (endpoint->tcp.cc == TCP_CC_CUBIC) {
		tcp_cubic_grow_locked(endpoint, acked, mss);
		return;
	}

	/* Reno's: a segment for each window acknowledged. */
	endpoint->tcp.cwnd_acked += acked;
	if (endpoint->tcp.cwnd_acked < endpoint->tcp.cwnd)
		return;
	endpoint->tcp.cwnd_acked -= endpoint->tcp.cwnd;
	if (endpoint->tcp.cwnd <= TCP_CWND_MAX - mss)
		endpoint->tcp.cwnd += mss;
}

/*
 * Takes a loss into the congestion window (RFC 5681 sections 3.1 and
 * 3.2): the threshold becomes half of what was in flight, at least two
 * segments; the window becomes the threshold after a fast retransmit, one
 * segment after a timeout.  A timeout repeated within the recovery an
 * earlier timeout started (what it resends the timer has resent already)
 * holds the threshold and only takes the window to one segment.  The
 * caller holds the socket lock.
 */
static void
tcp_cwnd_loss_locked(
	struct tcp_endpoint *endpoint,
	int timeout,
	int repeated)
{
	uint32_t flight;
	uint32_t mss;
	uint32_t threshold;

	/* A connection not yet sending has no window to cut. */
	if (endpoint->tcp.cwnd == 0)
		return;
	mss = tcp_segment_size_locked(endpoint);

	/* A loss ends the first slow start, and HyStart++ with it (RFC 9406 section 4.3). */
	endpoint->tcp.hs_state = TCP_HYSTART_DONE;

	/*
	 * BBR saves its window and model; after a timeout, every segment out
	 * presumed lost, it lets one segment go (draft-ietf-ccwg-bbr section
	 * 5.6.2, OnEnterRTO and OnEnterFastRecovery).
	 */
	if (endpoint->tcp.cc == TCP_CC_BBR) {
		flight = 0;
		if (!timeout)
			flight = tcp_rate_in_flight_locked(endpoint);

		/* Hands the window to BBR's recovery. */
		tcp_bbr_recovery_enter(&endpoint->tcp.bbr, endpoint->tcp.cwnd, timeout, flight, endpoint->tcp.recovery != 0);
		endpoint->tcp.cwnd = endpoint->tcp.bbr.cwnd;
		endpoint->tcp.cwnd_acked = 0;
		return;
	}

	/*
	 * A repeated timeout: the threshold is held constant (RFC 5681
	 * section 3.1, the segment having been resent by way of the timer).
	 */
	if (timeout && repeated) {
		endpoint->tcp.cwnd = mss;
		endpoint->tcp.cwnd_acked = 0;
		return;
	}

	/* What was sent and not acknowledged, which CUBIC cuts its own way. */
	flight = tcp_sent_end_locked(endpoint) - endpoint->tcp.send_unacknowledged;
	if (endpoint->tcp.cc == TCP_CC_CUBIC) {
		tcp_cubic_loss_locked(endpoint, flight, timeout);
		return;
	}

	/* Reno's: half of it, at least two segments. */
	threshold = flight / 2U;
	if (threshold < 2U * mss)
		threshold = 2U * mss;
	endpoint->tcp.ssthresh = threshold;

	/* The window to go on with. */
	if (timeout)
		endpoint->tcp.cwnd = mss;
	else
		endpoint->tcp.cwnd = threshold;
	endpoint->tcp.cwnd_acked = 0;
}

/*
 * Starts the measure of whether the congestion window limits the sending
 * afresh, where the window is set apart from its growth (the start of the
 * sending, the end of a recovery, an undo, a timeout's go-back-N, a
 * smaller segment size, another congestion control): a window of data to
 * the end of what was sent, holding what is in flight now and not full,
 * and no CUBIC epoch.  The caller holds the socket lock.
 */
static void
tcp_cwnd_usage_reset_locked(
	struct tcp_endpoint *endpoint)
{
	uint32_t sent_end;

	/* A window of data to the end of what was sent, holding what is in flight, not yet full. */
	sent_end = tcp_sent_end_locked(endpoint);
	endpoint->tcp.cwnd_usage_end = sent_end;
	endpoint->tcp.cwnd_max_flight = sent_end - endpoint->tcp.send_unacknowledged;
	endpoint->tcp.cwnd_limited = 0;

	/* CUBIC's epoch starts again at the next acknowledgement of congestion avoidance. */
	endpoint->tcp.cubic_epoch_started = 0;
	endpoint->tcp.cubic_limited_since_ms = 0;
}

/*
 * Tells whether the congestion window has no room for another segment of
 * mss bytes, by the measure the sending is held to
 * (tcp_unsent_fits_cwnd_locked): in a recovery with PRR what is in the
 * network, otherwise what was sent and not acknowledged.  The caller
 * holds the socket lock.
 *
 * Procedure referenced:
 * Linux 7.2 net/ipv4/tcp_output.c (tcp_write_xmit: the window is full
 * once what is in flight reaches it; counted there in segments, here in
 * bytes, so a window less than a segment from full is full).
 */
static int
tcp_cwnd_full_locked(
	const struct tcp_endpoint *endpoint,
	uint32_t mss)
{
	uint32_t flight;

	/* What the window is measured against. */
	if (endpoint->tcp.prr_on != 0) {
		/* In a recovery with PRR, the bytes in the network (RFC 6937). */
		flight = endpoint->tcp.prr_pipe;
	} else {
		/* Otherwise what was sent and not acknowledged. */
		flight = tcp_sent_end_locked(endpoint) - endpoint->tcp.send_unacknowledged;
	}

	/* No room for another segment: the window is full. */
	if ((uint64_t)flight + mss > endpoint->tcp.cwnd)
		return 1;

	/* Room for one more. */
	return 0;
}

/*
 * Takes the end of a sending into the measure of whether the congestion
 * window limits it: a sending that handed the device a segment (sent),
 * or that ended with the window full or holding a queued segment back
 * (blocked).  A window of data ends once the acknowledgements reach its
 * end, and the first such sending after that starts the next one with
 * its own fullness and flight.  Within a window of data, a full window
 * is kept to its end, and while it is not full the most in flight is
 * kept; either moves the end to what is sent now.  The caller holds the
 * socket lock.
 *
 * Procedure referenced:
 * Linux 7.2 net/ipv4/tcp_output.c (tcp_write_xmit: is_cwnd_limited once
 * what is in flight reaches the window, and the call only after a
 * sending that sent or found the window full; tcp_cwnd_validate: the
 * tracking of is_cwnd_limited, max_packets_out and cwnd_usage_seq).
 */
static void
tcp_cwnd_validate_locked(
	struct tcp_endpoint *endpoint,
	int sent,
	int blocked)
{
	uint32_t sent_end;
	uint32_t flight;
	uint32_t mss;
	int limited;
	int ended;

	/* A connection not yet sending has no window to measure. */
	if (endpoint->tcp.cwnd == 0)
		return;

	/* Whether the window is full: one that held a queued segment back is. */
	limited = blocked;
	if (!limited) {
		mss = tcp_segment_size_locked(endpoint);
		limited = tcp_cwnd_full_locked(endpoint, mss);
	}

	/* A sending that sent nothing into a window with room tells nothing. */
	if (!sent && !limited)
		return;

	/* What is in flight now, and whether the acknowledgements reached the window of data's end. */
	sent_end = tcp_sent_end_locked(endpoint);
	flight = sent_end - endpoint->tcp.send_unacknowledged;
	ended = tcp_sequence_at_or_before(endpoint->tcp.cwnd_usage_end, endpoint->tcp.send_unacknowledged);

	/*
	 * A new window of data, a full window, or more in flight than a
	 * window of data not yet full has seen, is measured from this
	 * sending, to the end of what is sent now.
	 */
	if (ended ||
	    limited ||
	    (endpoint->tcp.cwnd_limited == 0 &&
	     flight > endpoint->tcp.cwnd_max_flight)) {
		endpoint->tcp.cwnd_limited = (unsigned)limited;
		endpoint->tcp.cwnd_max_flight = flight;
		endpoint->tcp.cwnd_usage_end = sent_end;
	}
}

/*
 * Tells whether the congestion window may grow because the sending uses
 * it: it was full in this window of data; or, in slow start, it is less
 * than twice the most in flight, so a sending that uses half of it still
 * lets slow start double it, and no more.  The caller holds the socket
 * lock.
 *
 * Procedure referenced:
 * Linux 7.2 include/net/tcp.h (tcp_is_cwnd_limited), and RFC 7661
 * section 4.2 and RFC 9438 section 5.8 (no growth while the window is
 * not used).
 */
static int
tcp_cwnd_limited_locked(
	const struct tcp_endpoint *endpoint)
{
	/* A window of data in which the window was full. */
	if (endpoint->tcp.cwnd_limited != 0)
		return 1;

	/* Slow start: in use while less than twice the most in flight. */
	if (endpoint->tcp.cwnd < endpoint->tcp.ssthresh) {
		/* Less than twice: the sending uses it. */
		if ((uint64_t)endpoint->tcp.cwnd < 2ULL * endpoint->tcp.cwnd_max_flight)
			return 1;

		/* Twice that or more: not in use. */
		return 0;
	}

	/* Congestion avoidance, the window never full: not in use. */
	return 0;
}

/*
 * Starts HyStart++ watching the first slow start afresh (RFC 9406): no
 * round begun, no least round trip yet, not in Conservative Slow Start.
 * The caller holds the socket lock.
 */
static void
tcp_hystart_reset_locked(
	struct tcp_endpoint *endpoint)
{
	/* Slow start, with nothing measured. */
	endpoint->tcp.hs_state = TCP_HYSTART_SLOW_START;
	endpoint->tcp.hs_round_set = 0;
	endpoint->tcp.hs_samples = 0;
	endpoint->tcp.hs_css_rounds = 0;
	endpoint->tcp.hs_round_end = 0;
	endpoint->tcp.hs_cur_min_us = UINT32_MAX;
	endpoint->tcp.hs_last_min_us = UINT32_MAX;
	endpoint->tcp.hs_css_base_us = UINT32_MAX;
	endpoint->tcp.hs_css_rem = 0;
}

/*
 * Takes an acknowledgement of the first slow start into HyStart++ (RFC
 * 9406 section 4.3).  One that reaches the round's end starts the next
 * round, the least round trip of the one before kept; Conservative Slow
 * Start ends in congestion avoidance at the window it reached once it has
 * lasted CSS_ROUNDS rounds.  The sample, when the acknowledgement gave
 * one, goes into the round's least.  Once the round has N_RTT_SAMPLE
 * samples, a least RttThresh above the last round's starts Conservative
 * Slow Start, and in it a least back below the one that started it
 * returns to slow start.  The caller holds the socket lock; the
 * acknowledgement moved SND.UNA outside a recovery.
 */
static void
tcp_hystart_ack_locked(
	struct tcp_endpoint *endpoint,
	uint32_t acknowledgement,
	int sampled,
	uint32_t sample_us)
{
	uint32_t threshold;
	int reached;

	/* Only in the first slow start: not once it is done, nor without a window, nor under BBR, which has its own. */
	if (endpoint->tcp.hs_state == TCP_HYSTART_DONE || endpoint->tcp.cwnd == 0 || endpoint->tcp.cc == TCP_CC_BBR)
		return;

	/* Switched off: plain slow start, and none of Conservative Slow Start's slower growth. */
	if (tcp_hystart_enabled == 0) {
		endpoint->tcp.hs_state = TCP_HYSTART_SLOW_START;
		return;
	}

	/* A threshold set (by a loss, even one undone since) means the first slow start is over. */
	if (endpoint->tcp.ssthresh != UINT32_MAX) {
		endpoint->tcp.hs_state = TCP_HYSTART_DONE;
		return;
	}

	/* The first acknowledgement, or one that reaches the round's end, starts a round to the end of what was sent. */
	reached = 1;
	if (endpoint->tcp.hs_round_set != 0)
		reached = tcp_sequence_at_or_before(endpoint->tcp.hs_round_end, acknowledgement);

	/* A new round starts, with the minimum of the last one kept. */
	if (reached) {
		endpoint->tcp.hs_last_min_us = endpoint->tcp.hs_cur_min_us;
		endpoint->tcp.hs_cur_min_us = UINT32_MAX;
		endpoint->tcp.hs_samples = 0;
		endpoint->tcp.hs_round_end = tcp_sent_end_locked(endpoint);
		endpoint->tcp.hs_round_set = 1;

		/* A round more of Conservative Slow Start; after the last, congestion avoidance from the window reached. */
		if (endpoint->tcp.hs_state == TCP_HYSTART_CSS) {
			endpoint->tcp.hs_css_rounds++;
			if (endpoint->tcp.hs_css_rounds >= TCP_HYSTART_CSS_ROUNDS) {
				endpoint->tcp.ssthresh = endpoint->tcp.cwnd;
				endpoint->tcp.hs_state = TCP_HYSTART_DONE;
				endpoint->tcp.counters.hystart_exits++;
				return;
			}
		}
	}

	/* The sample goes into the round's least. */
	if (sampled) {
		if (sample_us < endpoint->tcp.hs_cur_min_us)
			endpoint->tcp.hs_cur_min_us = sample_us;

		/* Counts the sample, up to the number a round needs. */
		if (endpoint->tcp.hs_samples < TCP_HYSTART_N_RTT_SAMPLE)
			endpoint->tcp.hs_samples++;
	}

	/* Nothing is decided before the round has its samples. */
	if (endpoint->tcp.hs_samples < TCP_HYSTART_N_RTT_SAMPLE)
		return;

	/* In Conservative Slow Start, a round trip back below the one that started it returns to slow start. */
	if (endpoint->tcp.hs_state == TCP_HYSTART_CSS) {
		if (endpoint->tcp.hs_cur_min_us < endpoint->tcp.hs_css_base_us) {
			endpoint->tcp.hs_state = TCP_HYSTART_SLOW_START;
			endpoint->tcp.hs_css_base_us = UINT32_MAX;
			endpoint->tcp.hs_css_rounds = 0;
		}

		/* Conservative Slow Start has nothing more to decide in this round. */
		return;
	}

	/* Slow start compares with the round before, which needs samples of its own. */
	if (endpoint->tcp.hs_last_min_us == UINT32_MAX)
		return;

	/* RttThresh: an eighth of the last round's least, within 4 and 16 ms. */
	threshold = endpoint->tcp.hs_last_min_us / TCP_HYSTART_MIN_RTT_DIVISOR;
	if (threshold < TCP_HYSTART_MIN_RTT_THRESH_US)
		threshold = TCP_HYSTART_MIN_RTT_THRESH_US;

	/* At most the largest threshold. */
	if (threshold > TCP_HYSTART_MAX_RTT_THRESH_US)
		threshold = TCP_HYSTART_MAX_RTT_THRESH_US;

	/* A round trip grown by that much: the queue is building, and Conservative Slow Start begins. */
	if ((uint64_t)endpoint->tcp.hs_cur_min_us >= (uint64_t)endpoint->tcp.hs_last_min_us + threshold) {
		endpoint->tcp.hs_css_base_us = endpoint->tcp.hs_cur_min_us;
		endpoint->tcp.hs_state = TCP_HYSTART_CSS;
		endpoint->tcp.hs_css_rounds = 0;
		endpoint->tcp.hs_css_rem = 0;
	}
}

/*
 * Starts a connection that sent no data for longer than its timeout again
 * from the initial window (RFC 5681 section 4.1,
 * net.tcp.slow_start_after_idle): the window it had says nothing of the
 * path any more.  The threshold keeps at least three quarters of the
 * window it had, as Linux's tcp_cwnd_restart does, so slow start takes it
 * back there.  The caller holds the socket lock, about to send new data
 * with nothing in flight.
 */
static void
tcp_idle_restart_locked(
	struct tcp_endpoint *endpoint,
	uint64_t now)
{
	uint64_t rto;
	uint32_t mss;
	uint32_t window;
	uint32_t threshold;

	/* Switched off, or BBR, which restarts from idle its own way (tcp_bbr_transmit). */
	if (tcp_idle_restart_enabled == 0 || endpoint->tcp.cc == TCP_CC_BBR)
		return;

	/* No window yet, or no data sent before. */
	if (endpoint->tcp.cwnd == 0 || endpoint->tcp.last_send_ticks == 0)
		return;

	/* Idle for no longer than the timeout (before any backoff): the window stands. */
	rto = tcp_rto_locked(endpoint);
	if (now <= endpoint->tcp.last_send_ticks || now - endpoint->tcp.last_send_ticks <= rto)
		return;

	/* The restart window is the initial one; a smaller window stands. */
	mss = tcp_segment_size_locked(endpoint);
	window = tcp_initial_window(mss);
	if (endpoint->tcp.cwnd <= window)
		return;

	/* The threshold keeps three quarters of the window the connection had. */
	threshold = endpoint->tcp.cwnd / 2U + endpoint->tcp.cwnd / 4U;
	if (endpoint->tcp.ssthresh < threshold)
		endpoint->tcp.ssthresh = threshold;

	/* The window starts again, its use and CUBIC's epoch measured afresh. */
	endpoint->tcp.cwnd = window;
	endpoint->tcp.cwnd_acked = 0;
	tcp_cwnd_usage_reset_locked(endpoint);
}

/*
 * Gives the time bytes take at the connection's pacing rate, in
 * microseconds: the window over the smoothed round trip, times 2 in slow
 * start and 1.2 after it.  0 when pacing is off or there is no rate yet
 * (no window or no round-trip sample).  The caller holds the socket lock.
 */
static uint32_t
tcp_pace_interval_us_locked(
	const struct tcp_endpoint *endpoint,
	uint32_t bytes)
{
	uint64_t ratio;
	uint64_t interval;

	/* BBR paces at its own rate, whatever net.tcp.pacing says (0: none yet). */
	if (endpoint->tcp.cc == TCP_CC_BBR) {
		if (endpoint->tcp.bbr.pacing_rate == 0)
			return 0;

		/* Spreads the bytes over BBR's pacing rate, within a quarter of the range. */
		interval = (uint64_t)bytes * 1000000U / endpoint->tcp.bbr.pacing_rate;
		if (interval > UINT32_MAX / 4U)
			interval = UINT32_MAX / 4U;

		/* Succeeded: the interval BBR's rate gives. */
		return (uint32_t)interval;
	}

	/* Pacing off, or no rate. */
	if (tcp_pacing_enabled == 0)
		return 0;

	/* Needs a window and a round trip sample to derive a rate. */
	if (endpoint->tcp.cwnd == 0 || endpoint->tcp.rtt_samples == 0 || endpoint->tcp.srtt_us == 0)
		return 0;

	/* The ratio, in tenths. */
	ratio = TCP_PACE_RATIO_AVOIDANCE;
	if (endpoint->tcp.cwnd < endpoint->tcp.ssthresh)
		ratio = TCP_PACE_RATIO_SLOW_START;

	/* bytes x SRTT / (ratio x cwnd), within 32 bits. */
	interval = (uint64_t)bytes * endpoint->tcp.srtt_us * 10U / (ratio * endpoint->tcp.cwnd);
	if (interval > UINT32_MAX / 4U)
		interval = UINT32_MAX / 4U;

	/* Succeeded: the time at the rate. */
	return (uint32_t)interval;
}

/*
 * Tells how long pacing holds the next segment back, in microseconds (0:
 * it goes now): the time the sending has caught up to may be no more than
 * a quantum ahead of now, the quantum being TCP_PACE_QUANTUM_US or two
 * segments' time at the rate, whichever is longer.  The caller holds the
 * socket lock.
 */
static uint32_t
tcp_pace_wait_us_locked(
	const struct tcp_endpoint *endpoint,
	uint32_t now_us)
{
	uint32_t quantum;
	uint32_t pair;
	uint32_t mss;
	int32_t ahead;

	/* Nothing sent at a rate yet. */
	if (endpoint->tcp.pace_set == 0)
		return 0;

	/* The quantum; no rate (pacing switched off since) holds nothing. */
	mss = tcp_segment_size_locked(endpoint);
	pair = tcp_pace_interval_us_locked(endpoint, 2U * mss);
	if (pair == 0)
		return 0;

	/* The quantum is at least the interval of a pair of segments. */
	quantum = TCP_PACE_QUANTUM_US;
	if (pair > quantum)
		quantum = pair;

	/* Within the quantum of now, it goes. */
	ahead = (int32_t)(endpoint->tcp.pace_next_us - now_us);
	if (ahead <= (int32_t)quantum)
		return 0;

	/* Succeeded: the wait until it is. */
	return (uint32_t)ahead - quantum;
}

/*
 * Holds what waits to be sent (the unsent entries, or the holes of a
 * recovery) back for pacing: the output retry sends it once the wait is
 * over, rounded up to a tick, or sooner when it is due sooner.
 * net.tcpstats counts the hold.  The caller holds the socket lock.
 */
static void
tcp_pace_hold_locked(
	struct tcp_endpoint *endpoint,
	uint32_t wait_us,
	uint64_t now)
{
	uint64_t deadline;

	/* The hold, counted. */
	endpoint->tcp.counters.pacing_waits++;

	/* The earlier of the retry set and the end of the wait. */
	deadline = now + kern_us_to_ticks(wait_us);
	if (endpoint->tcp.output_retry_deadline == 0 || deadline < endpoint->tcp.output_retry_deadline)
		endpoint->tcp.output_retry_deadline = deadline;
}

/*
 * Moves the paced time on by a data segment's time at the rate, from now
 * when the sending had fallen behind it: an idle time leaves no credit
 * for a burst.  With no rate the pacing stops.  The caller holds the
 * socket lock.
 */
static void
tcp_pace_note_sent_locked(
	struct tcp_endpoint *endpoint,
	uint32_t length,
	uint32_t now_us)
{
	uint32_t interval;
	int32_t behind;

	/* No rate: nothing is paced. */
	interval = tcp_pace_interval_us_locked(endpoint, length);
	if (interval == 0) {
		endpoint->tcp.pace_set = 0;
		return;
	}

	/* From now when nothing was paced or the sending had fallen behind. */
	if (endpoint->tcp.pace_set == 0) {
		endpoint->tcp.pace_next_us = now_us;
	} else {
		behind = (int32_t)(now_us - endpoint->tcp.pace_next_us);
		if (behind > 0)
			endpoint->tcp.pace_next_us = now_us;
	}

	/* The segment's time at the rate. */
	endpoint->tcp.pace_next_us += interval;
	endpoint->tcp.pace_set = 1;
}

/* Gives the time CUBIC counts in: the kernel's ticks in milliseconds. */
static uint64_t
tcp_cc_now_ms(
	void)
{
	uint64_t ticks;
	uint64_t now;

	/* The ticks since boot, in milliseconds. */
	ticks = sched_ticks();
	now = kern_ticks_to_ms(ticks);
	return now;
}

/*
 * Grows the window in congestion avoidance as CUBIC does (RFC 9438
 * sections 4.2 to 4.5), for acked bytes newly acknowledged while the
 * window is in use.  An epoch starts at the first such acknowledgement:
 * K and the origin from the window before the last loss (K = 0 at the
 * window found after a timeout, section 4.8), W_est at the window.  The
 * time the window went unused since moves the epoch on.  The window goes
 * towards W_cubic one round trip ahead, at most half again a round trip,
 * and never below W_est while W_cubic is.  The caller holds the socket
 * lock.
 */
static void
tcp_cubic_grow_locked(
	struct tcp_endpoint *endpoint,
	uint32_t acked,
	uint32_t mss)
{
	uint64_t now;
	uint64_t elapsed;
	uint64_t rtt_ms;
	uint64_t target;
	uint64_t ceiling;
	uint64_t growth;
	uint64_t estimate;
	uint64_t share;
	uint32_t cwnd;
	uint32_t w_cubic;

	/* Reads the time and the window the epoch is measured from. */
	now = tcp_cc_now_ms();
	cwnd = endpoint->tcp.cwnd;

	/* Starts the epoch, when none runs. */
	if (endpoint->tcp.cubic_epoch_started == 0) {
		endpoint->tcp.cubic_epoch_started = 1;
		endpoint->tcp.cubic_epoch_ms = now;
		endpoint->tcp.cubic_limited_since_ms = 0;
		endpoint->tcp.cubic_w_est = cwnd;
		endpoint->tcp.cubic_est_rem = 0;
		endpoint->tcp.cubic_grow_rem = 0;
		endpoint->tcp.cwnd_acked = 0;

		/* K and the origin: the window found after a timeout, or the window before the last loss. */
		if (endpoint->tcp.cubic_after_timeout != 0) {
			endpoint->tcp.cubic_k_ms = 0;
			endpoint->tcp.cubic_origin = cwnd;
			endpoint->tcp.cubic_w_max = cwnd;

			/* The timeout's mark ends once no recovery runs. */
			if (endpoint->tcp.recovery == 0)
				endpoint->tcp.cubic_after_timeout = 0;
		} else if (cwnd < endpoint->tcp.cubic_w_max) {
			endpoint->tcp.cubic_k_ms = tcp_cubic_k_ms(endpoint->tcp.cubic_w_max, cwnd, mss);
			endpoint->tcp.cubic_origin = endpoint->tcp.cubic_w_max;
		} else {
			endpoint->tcp.cubic_k_ms = 0;
			endpoint->tcp.cubic_origin = cwnd;
		}
	}

	/* The time the window went unused does not count in the epoch (section 4.2). */
	if (endpoint->tcp.cubic_limited_since_ms != 0) {
		/* Moves the epoch on by the time since, unless the clock is behind it. */
		if (now > endpoint->tcp.cubic_limited_since_ms)
			endpoint->tcp.cubic_epoch_ms += now - endpoint->tcp.cubic_limited_since_ms;
		endpoint->tcp.cubic_limited_since_ms = 0;
	}

	/* The time into the epoch, none when the clock is behind its start. */
	elapsed = 0;
	if (now > endpoint->tcp.cubic_epoch_ms)
		elapsed = now - endpoint->tcp.cubic_epoch_ms;

	/* The round trip, none before a sample. */
	rtt_ms = 0;
	if (endpoint->tcp.rtt_samples != 0)
		rtt_ms = endpoint->tcp.srtt_us / 1000U;

	/* The target: W_cubic a round trip ahead, within the window and half again (section 4.4). */
	target = tcp_cubic_window(endpoint->tcp.cubic_origin, endpoint->tcp.cubic_k_ms, elapsed + rtt_ms, mss);
	ceiling = (uint64_t)cwnd + cwnd / 2U;
	if (target > ceiling)
		target = ceiling;

	/*
	 * Towards it: (target - cwnd) / cwnd of the bytes acknowledged, a
	 * segment of growth for each segment of them, the remainder carried
	 * (section 4.5).
	 */
	if (target > cwnd) {
		growth = (uint64_t)acked * (target - cwnd) + endpoint->tcp.cubic_grow_rem;
		endpoint->tcp.cwnd_acked += (uint32_t)(growth / cwnd);
		endpoint->tcp.cubic_grow_rem = (uint32_t)(growth % cwnd);
	}

	/* The segments of growth that came. */
	while (endpoint->tcp.cwnd_acked >= mss) {
		endpoint->tcp.cwnd_acked -= mss;

		/* A segment is added unless the window would pass its largest. */
		if (endpoint->tcp.cwnd <= TCP_CWND_MAX - mss)
			endpoint->tcp.cwnd += mss;
	}

	/*
	 * Value referenced:
	 * RFC 9438 section 4.3: alpha = 3 (1 - beta) / (1 + beta), 0.529
	 * with beta = 0.7, taken as 529 thousandths; 1 once W_est reaches
	 * the window before the loss.
	 */
	share = 529U;
	if (endpoint->tcp.cubic_w_est >= endpoint->tcp.cubic_cwnd_prior)
		share = 1000U;

	/* W_est grows by alpha segments a window acknowledged, the remainder carried. */
	estimate = share * acked * mss + endpoint->tcp.cubic_est_rem;
	endpoint->tcp.cubic_w_est += (uint32_t)(estimate / (1000ULL * cwnd));
	endpoint->tcp.cubic_est_rem = (uint32_t)(estimate % (1000ULL * cwnd));

	/* W_est stays within the largest window. */
	if (endpoint->tcp.cubic_w_est > TCP_CWND_MAX)
		endpoint->tcp.cubic_w_est = TCP_CWND_MAX;

	/* Where W_cubic now (no round trip ahead) is below W_est, the window is at least W_est (section 4.3). */
	w_cubic = tcp_cubic_window(endpoint->tcp.cubic_origin, endpoint->tcp.cubic_k_ms, elapsed, mss);
	if (w_cubic < endpoint->tcp.cubic_w_est && endpoint->tcp.cwnd < endpoint->tcp.cubic_w_est)
		endpoint->tcp.cwnd = endpoint->tcp.cubic_w_est;
}

/*
 * Takes a loss into CUBIC's window (RFC 9438 sections 4.6 to 4.8): the
 * window before it becomes W_max, less when it is below the one before
 * (fast convergence), and cwnd_prior; the threshold becomes beta of what
 * was in flight, at least two segments; the window becomes the threshold
 * after a fast retransmit, one segment after a timeout, whose next epoch
 * starts at the window it finds.  The epoch ends.  The caller holds the
 * socket lock.
 */
static void
tcp_cubic_loss_locked(
	struct tcp_endpoint *endpoint,
	uint32_t flight,
	int timeout)
{
	uint64_t threshold;
	uint32_t mss;
	uint32_t cwnd;

	/* The segment size and the window the loss finds. */
	mss = tcp_segment_size_locked(endpoint);
	cwnd = endpoint->tcp.cwnd;

	/*
	 * Value referenced:
	 * RFC 9438 section 4.7: below the last W_max, W_max = cwnd (1 + beta)
	 * / 2, 17 / 20 with beta = 0.7.
	 */
	if (cwnd < endpoint->tcp.cubic_w_max)
		endpoint->tcp.cubic_w_max = (uint32_t)((uint64_t)cwnd * 17U / 20U);
	else
		endpoint->tcp.cubic_w_max = cwnd;
	endpoint->tcp.cubic_cwnd_prior = cwnd;

	/*
	 * Value referenced:
	 * RFC 9438 section 4.6: ssthresh = flight_size beta, beta = 0.7, at
	 * least two segments.
	 */
	threshold = (uint64_t)flight * 7U / 10U;
	if (threshold < 2ULL * mss)
		threshold = 2ULL * mss;
	endpoint->tcp.ssthresh = (uint32_t)threshold;

	/* The window to go on with, and the epoch ended. */
	if (timeout) {
		endpoint->tcp.cwnd = mss;
		endpoint->tcp.cubic_after_timeout = 1;
	} else {
		endpoint->tcp.cwnd = (uint32_t)threshold;
		endpoint->tcp.cubic_after_timeout = 0;
	}

	/* The growth carried and the epoch's measures start over. */
	endpoint->tcp.cwnd_acked = 0;
	endpoint->tcp.cubic_epoch_started = 0;
	endpoint->tcp.cubic_limited_since_ms = 0;
}

/*
 * Has a connection use another congestion control: the window and the
 * threshold stay, the measures of the one before go (its growth towards
 * the next segment, the round of the window's use, CUBIC's epoch and its
 * memory of the last loss).  The caller holds the socket lock.
 */
static void
tcp_cc_set_locked(
	struct tcp_endpoint *endpoint,
	unsigned cc)
{
	/* The same control: nothing to start again. */
	if (endpoint->tcp.cc == cc)
		return;

	/* The new one, with nothing of the old one's. */
	endpoint->tcp.cc = cc;
	endpoint->tcp.cwnd_acked = 0;
	endpoint->tcp.cubic_w_max = 0;
	endpoint->tcp.cubic_cwnd_prior = 0;
	endpoint->tcp.cubic_after_timeout = 0;

	/* The window's use is measured afresh for it. */
	tcp_cwnd_usage_reset_locked(endpoint);

	/* BBR starts its model from the window there is. */
	if (cc == TCP_CC_BBR)
		tcp_bbr_start_locked(endpoint);
}

/*
 * Owes the peer an acknowledgement of more in-order segments (segments:
 * one, or as many as a packet GRO merged stands for): the second sends it
 * at once (RFC 5681 section 4.2); a first one waits on the list of delayed
 * acknowledgements, which the network worker flushes when it has taken the
 * input that had arrived.
 */
static void
tcp_ack_delay(
	struct tcp_endpoint *endpoint,
	unsigned segments)
{
	struct socket *socket;
	unsigned long irq;
	unsigned owed;
	int listing;

	/* Counts them as owed under the lock. */
	socket = &endpoint->tcp.inet.socket;
	irq = spin_lock_irqsave(&socket->lock);

	owed = tcp_ack_owe_locked(endpoint, segments, &listing);

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Acknowledges now, or puts the connection on the list. */
	tcp_ack_owed_send(endpoint, owed, listing);
}

/*
 * Counts segments more as owed an acknowledgement and reports how many are
 * owed then; *listing is set when the caller is to put the connection on the
 * list of delayed acknowledgements (tcp_ack_owed_send).  The caller holds
 * the socket lock.
 */
static unsigned
tcp_ack_owe_locked(
	struct tcp_endpoint *endpoint,
	unsigned segments,
	int *listing)
{
	unsigned owed;

	/* The count with these. */
	endpoint->tcp.ack_owed += segments;
	owed = endpoint->tcp.ack_owed;

	/* A first one waits on the list, once. */
	*listing = 0;
	if (owed < TCP_ACK_SEGMENTS && endpoint->tcp.ack_listed == 0) {
		endpoint->tcp.ack_listed = 1;
		*listing = 1;
	}

	/* Succeeded: how many are owed. */
	return owed;
}

/*
 * Does what tcp_ack_owe_locked's answer asks, without the socket lock: the
 * acknowledgement now, or the connection on the list.
 */
static void
tcp_ack_owed_send(
	struct tcp_endpoint *endpoint,
	unsigned owed,
	int listing)
{
	struct socket *socket;
	unsigned long irq;
	int referenced;

	/* The second segment (or the TCP_ACK_SEGMENTS-th) is acknowledged now. */
	if (owed >= TCP_ACK_SEGMENTS) {
		(void)tcp_send_ack(endpoint, 0);
		return;
	}

	/* Already on the list: the flush acknowledges this one too. */
	if (!listing)
		return;

	/* A socket that is closing gets its acknowledgement now rather than a reference. */
	socket = &endpoint->tcp.inet.socket;
	referenced = socket_tryref(socket);
	if (!referenced) {
		irq = spin_lock_irqsave(&socket->lock);

		endpoint->tcp.ack_listed = 0;

		spin_unlock_irqrestore(&socket->lock, irq);

		/* Acknowledges now, without the reference the socket would not give. */
		(void)tcp_send_ack(endpoint, 0);
		return;
	}

	/* On the list, with the reference the flush drops. */
	irq = spin_lock_irqsave(&tcp_ack_lock);

	endpoint->tcp.ack_next = tcp_ack_head;
	tcp_ack_head = &endpoint->tcp;

	spin_unlock_irqrestore(&tcp_ack_lock, irq);
}

/*
 * Sends the delayed acknowledgements still owed, and empties the list.
 */
void
tcp_ack_flush(
	void)
{
	struct tcp_socket *list;
	struct tcp_socket *next;
	struct tcp_endpoint *endpoint;
	struct socket *socket;
	unsigned long irq;
	unsigned owed;

	/* Nothing is owed: the worker, which flushes, is also the one that lists. */
	list = __atomic_load_n(&tcp_ack_head, __ATOMIC_RELAXED);
	if (list == NULL)
		return;

	/* Takes the whole list. */
	irq = spin_lock_irqsave(&tcp_ack_lock);

	list = tcp_ack_head;
	tcp_ack_head = NULL;

	spin_unlock_irqrestore(&tcp_ack_lock, irq);

	/* Each connection still owing one sends it; one that sent anything since owes none. */
	while (list != NULL) {
		next = list->ack_next;
		socket = &list->inet.socket;
		endpoint = tcp_endpoint(socket);
		irq = spin_lock_irqsave(&socket->lock);

		owed = endpoint->tcp.ack_owed;
		endpoint->tcp.ack_listed = 0;
		endpoint->tcp.ack_next = NULL;
		if (endpoint->tcp.state == TCP_CLOSED)
			owed = 0;

		spin_unlock_irqrestore(&socket->lock, irq);

		/* Sends the acknowledgement owed, if the connection still owes one. */
		if (owed != 0)
			(void)tcp_send_ack(endpoint, 0);
		socket_release(socket);
		list = next;
	}
}

/*
 * Retires every segment the acknowledgement covers; timestamped says it
 * carries the timestamps of a connection that uses them, echo its TSecr.
 *
 * The caller holds the socket lock and frees the returned payloads once it
 * has released it.  The deadline restarts for whatever is still outstanding.
 */
static void
tcp_retire_acknowledged(
	struct tcp_endpoint *endpoint,
	uint32_t acknowledgement,
	int timestamped,
	uint32_t echo,
	struct tcp_discard *discard,
	uint64_t now)
{
	struct tcp_pending *entry;
	uint32_t end;
	unsigned sent;
	uint64_t rto;
	uint64_t timeout;
	int progressed = 0;
	int recovering;
	int ended;
	uint32_t acked = 0;
	int probe_answered = 0;
	int going_back;
	int beyond;
	int copy_jumbo;
	int small_acked;
	int before;
	int oldest_resent;
	int karn;
	int sampled;
	int echo_sampled;
	int prr_ended;
	int cwr_ended;
	int partial;
	int have_now_us;
	uint32_t now_us;
	uint32_t oldest_sent_us;
	uint32_t sample_us;
	uint32_t echo_us;
	uint32_t elapsed;

	/* Starts with no resent segment among those retired and no send time for the round trip. */
	karn = 0;
	oldest_sent_us = 0;
	have_now_us = 0;
	now_us = 0;

	/*
	 * Takes the covered entries off the front of the ring.  Only an entry
	 * handed to the device can be covered (an acknowledgement past what was
	 * sent is refused before this), so the unsent ones are never taken.
	 */
	for (;;) {
		/* Stops when no entry sent is left. */
		sent = tcp_sent_count_locked(endpoint);
		if (sent == 0)
			break;

		/* The oldest entry, and the sequence number after it. */
		entry = &endpoint->tcp.send_queue[endpoint->tcp.send_first];
		end = entry->sequence + entry->advance;

		/*
		 * Stops at the first segment the peer has not taken, compared
		 * modulo 2^32 so that it stays correct where the numbers wrap.
		 */
		before = tcp_sequence_before(acknowledgement, end);
		if (before)
			break;

		/* A probe answered ends the backoff of the closed window. */
		if (entry->probe != 0)
			probe_answered = 1;

		/* The sequence space taken, which TCP_MAXUNACKTIME counts as progress. */
		acked += entry->advance;

		/* The oldest segment retired times the round trip, unless any of them went twice. */
		if (entry->retransmitted != 0)
			karn = 1;

		/*
		 * What RACK and the rate estimation learn from a segment
		 * delivered.  A SACKed one was counted when its block came, so
		 * only a segment newly delivered here is noted: RACK's
		 * reordering check sees what the acknowledgement newly
		 * delivers (RFC 8985 section 6.2, step 3).  Procedure
		 * referenced: Linux 7.2 net/ipv4/tcp_input.c
		 * (tcp_clean_rtx_queue, which skips a segment already SACKed).
		 */
		if (entry->sacked == 0) {
			if (!have_now_us) {
				now_us = tcp_now_us();
				have_now_us = 1;
			}
			tcp_rack_note_delivered_locked(endpoint, entry);
			tcp_rate_delivered_locked(endpoint, entry, now_us);
		}

		/* A SACKed entry leaves the SACKed bytes. */
		if (entry->sacked != 0 && endpoint->tcp.sacked_bytes >= entry->length)
			endpoint->tcp.sacked_bytes -= entry->length;

		/* Remembers when the oldest acknowledged entry was sent. */
		if (!progressed)
			oldest_sent_us = entry->sent_us;

		/* Hands its copy to the caller to free, and takes it off the ring. */
		copy_jumbo = tcp_copy_is_jumbo(entry->packet);
		if (copy_jumbo && endpoint->tcp.send_jumbo != 0)
			endpoint->tcp.send_jumbo--;
		endpoint->tcp.send_bytes -= entry->length;
		tcp_discard_add(discard, entry->packet);
		entry->packet = NULL;
		endpoint->tcp.send_first =
		    tcp_send_slot(endpoint, 1U);
		endpoint->tcp.send_count--;
		progressed = 1;
	}

	/*
	 * An acknowledgement that takes nothing (a duplicate, which a peer
	 * sends for each segment after a gap, or the answer of a peer whose
	 * window is closed) leaves the timer as it is (RFC 6298 section 5.3):
	 * restarting it would put the resend of the lost segment off for as
	 * long as duplicates come.  The peer answered, so the attempts start
	 * over: a connection is not given up while its peer answers.  The
	 * backoff stays: the resends to a closed
	 * window keep doubling apart, and only a sample ends the backoff.
	 */
	if (!progressed) {
		endpoint->tcp.retransmit_count = 0;
		endpoint->tcp.retransmit_since = 0;
		endpoint->tcp.retransmit_refused = 0;
		return;
	}

	/* The round trip of the oldest segment retired, taken now, when Karn's rule allows it. */
	sampled = 0;
	sample_us = 0;
	if (!karn) {
		if (!have_now_us) {
			now_us = tcp_now_us();
			have_now_us = 1;
		}
		sample_us = now_us - oldest_sent_us;
		sampled = 1;
	}

	/*
	 * Where Karn's rule allows none, the timestamps give one (RFC 7323
	 * section 4.1, as Linux's tcp_rtt_tsopt_us): the time since the
	 * sending whose TSval the acknowledgement echoes, in whole
	 * milliseconds and at least one.  It is coarse, so only the timeout
	 * takes it, not HyStart++.  An echo from the future or from long ago
	 * gives none.
	 */
	echo_sampled = 0;
	echo_us = 0;
	if (!sampled && timestamped) {
		elapsed = tcp_timestamp_now(endpoint) - echo;
		if (elapsed < TCP_ECHO_SAMPLE_MAX_MS) {
			if (elapsed == 0)
				elapsed = 1;

			/* Takes the echo in microseconds. */
			echo_us = elapsed * 1000U;
			echo_sampled = 1;
		}
	}

	/*
	 * An acknowledgement that stops at a segment the peer reported held
	 * says the peer dropped it after all (it reneged, RFC 2018 section
	 * 8): the marks no longer say what the peer has.
	 */
	sent = tcp_sent_count_locked(endpoint);
	if (sent != 0 && endpoint->tcp.send_queue[endpoint->tcp.send_first].sacked != 0)
		tcp_sack_clear_locked(endpoint, 1);

	/*
	 * With the short segment sent before it acknowledged, a short last
	 * entry that Nagle's algorithm held may go.
	 */
	if (endpoint->tcp.send_small_outstanding != 0) {
		small_acked = tcp_sequence_at_or_before(endpoint->tcp.send_small_end, acknowledgement);
		if (small_acked)
			endpoint->tcp.send_small_outstanding = 0;
	}

	/*
	 * Unsent entries the congestion window held back (after a timeout's
	 * go-back-N, or a window cut by a loss) or Nagle's algorithm held go
	 * as far as the room this acknowledgement made: the network worker,
	 * which takes it, sends them on its next pass.
	 */
	if (endpoint->tcp.send_unsent != 0) {
		endpoint->tcp.output_retry_on_pass = 1;
		if (endpoint->tcp.output_retry_deadline == 0)
			endpoint->tcp.output_retry_deadline = now;
	}

	/*
	 * The timer follows whatever is now the oldest segment sent; with
	 * none, an unsent one starts it when it goes.  In a
	 * recovery (RFC 6582 section 3.2), an acknowledgement short of recover
	 * is a partial one: the next hole is resent at once rather than after
	 * another timeout; one that reaches recover ends the recovery.  The
	 * duplicates in a row start over.  Without SACK (and for a FIN alone
	 * with RACK off) the timer sends it at once.  With SACK it is a hole
	 * for the SACK resends once marked lost: by RACK, or with RACK off
	 * here.  With RACK on only RACK marks it (RFC 8985 section 9.2 rules
	 * RFC 6675's algorithm out beside RACK-TLP, and NewReno's guess that
	 * the next hole is lost is not RACK's mark).
	 */
	recovering = 0;
	if (endpoint->tcp.recovery != 0)
		recovering = tcp_sequence_before(acknowledgement, endpoint->tcp.recover);

	/*
	 * A recovery a timeout started that ends exactly at recover holds back
	 * the duplicates of recover; one beyond it lets them go.
	 */
	if (endpoint->tcp.dupack_guard != 0) {
		beyond = tcp_sequence_before(endpoint->tcp.dupack_guard_sequence, acknowledgement);
		if (beyond)
			endpoint->tcp.dupack_guard = 0;
	}

	/* The recovery ends here; one a timeout started, exactly at recover, guards its duplicates. */
	ended = 0;
	if (endpoint->tcp.recovery != 0 && !recovering) {
		ended = 1;
		if (endpoint->tcp.recovery_by_timeout != 0 && acknowledgement == endpoint->tcp.recover) {
			endpoint->tcp.dupack_guard = 1;
			endpoint->tcp.dupack_guard_sequence = acknowledgement;
		}

		/* Out of the recovery: recover means nothing until the next one. */
		endpoint->tcp.recovery = 0;
		endpoint->tcp.recovery_by_timeout = 0;

		/* RACK keeps a widened reordering window for a number of recoveries (RFC 8985 section 6.2, step 4). */
		if (endpoint->tcp.rack_reo_wnd_persist != 0) {
			endpoint->tcp.rack_reo_wnd_persist--;
			if (endpoint->tcp.rack_reo_wnd_persist == 0)
				endpoint->tcp.rack_reo_wnd_mult = 1;
		}

		/* The resends of this recovery are not those of the next. */
		tcp_sack_clear_locked(endpoint, 0);
	}

	/* PRR ends with the window at the threshold (RFC 6937). */
	prr_ended = 0;
	if (ended && endpoint->tcp.prr_on != 0) {
		endpoint->tcp.prr_on = 0;
		prr_ended = 1;
	}

	/* So does a cut for ECN marks outside a recovery, once what was sent at the cut is acknowledged. */
	if (!ended && endpoint->tcp.prr_on != 0 && endpoint->tcp.recovery == 0 && endpoint->tcp.ecn_recover_set != 0) {
		cwr_ended = tcp_sequence_at_or_before(endpoint->tcp.ecn_recover, acknowledgement);
		if (cwr_ended) {
			endpoint->tcp.prr_on = 0;
			prr_ended = 1;
			ended = 1;
		}
	}

	/* The backoff of a closed window ends when its probe is answered, and the persist state with it. */
	if (probe_answered) {
		endpoint->tcp.rto_backoff = 0;
		tcp_persist_leave_locked(endpoint);
	}

	/*
	 * An acknowledgement that took more than a byte is progress for
	 * TCP_MAXUNACKTIME (as FreeBSD counts it); with nothing left
	 * waiting, the time stops.
	 */
	if (endpoint->tcp.send_count == 0) {
		endpoint->tcp.unack_since = 0;
	} else if (acked > 1U) {
		endpoint->tcp.unack_since = now;
	}

	/*
	 * The congestion window grows with what the acknowledgement took
	 * (RFC 5681 section 3.1), but not in a recovery; one that ends here
	 * leaves it at the threshold set when the loss was found (RFC 6582
	 * section 3.2 step 3, this end not inflating it meanwhile).
	 */
	going_back = recovering && endpoint->tcp.recovery_by_timeout == 1U;
	if (ended) {
		if (endpoint->tcp.cwnd > endpoint->tcp.ssthresh || prr_ended)
			endpoint->tcp.cwnd = endpoint->tcp.ssthresh;
		endpoint->tcp.cwnd_acked = 0;

		/* BBR's window returns to at least what it saved (draft-ietf-ccwg-bbr section 5.6.2). */
		if (endpoint->tcp.cc == TCP_CC_BBR) {
			tcp_bbr_recovery_exit(&endpoint->tcp.bbr, endpoint->tcp.cwnd);
			endpoint->tcp.cwnd = endpoint->tcp.bbr.cwnd;
		}

		/* A cut whose resends all proved needless is undone (RFC 3708). */
		tcp_undo_try_locked(endpoint);

		/* The window's use is measured afresh after the recovery. */
		tcp_cwnd_usage_reset_locked(endpoint);
	} else if (going_back || (!recovering && endpoint->tcp.recovery == 0 && endpoint->tcp.prr_on == 0)) {
		/* HyStart++ watches the round trip of the first slow start before the window grows. */
		tcp_hystart_ack_locked(endpoint, acknowledgement, sampled, sample_us);
		tcp_cwnd_grow_locked(endpoint, acked);

		/* The send buffer follows the window grown. */
		tcp_send_auto_locked(endpoint);
	}

	/* The duplicates and the resends of the oldest start over, and the peer has answered. */
	endpoint->tcp.duplicate_acks = 0;
	endpoint->tcp.retransmit_count = 0;
	endpoint->tcp.retransmit_since = 0;
	endpoint->tcp.retransmit_refused = 0;
	sent = tcp_sent_count_locked(endpoint);

	/*
	 * The segments retired give a round-trip sample when none of them went
	 * more than once (Karn): the time since the oldest of them went.
	 */
	if (sampled)
		tcp_rtt_sample_us_locked(endpoint, sample_us);
	else if (echo_sampled)
		tcp_rtt_sample_us_locked(endpoint, echo_us);

	/* Derives the timeout from the new estimate. */
	rto = tcp_rto_locked(endpoint);

	/*
	 * No timer without a segment in flight, at once when recovering without
	 * SACK (an immediate resend, which does not double the timeout), else
	 * the timeout from now, backed off until a valid sample (Karn).  The
	 * sample above comes first, so the timeout is the new one.
	 */
	timeout = tcp_backoff_timeout(rto, endpoint->tcp.rto_backoff);
	endpoint->tcp.retransmit_immediate = 0;

	/* Notes whether the oldest segment was resent already within this recovery. */
	oldest_resent = 0;
	entry = NULL;
	if (sent != 0) {
		entry = &endpoint->tcp.send_queue[endpoint->tcp.send_first];
		oldest_resent = entry->resent != 0;
	}

	/* A partial acknowledgement whose next hole is still to be resent. */
	partial = 0;
	if (sent != 0 && recovering && !going_back && !oldest_resent)
		partial = 1;

	/* Sets the deadline by whether anything is in flight and whether to resend at once. */
	if (sent == 0) {
		endpoint->tcp.retransmit_deadline = 0;
	} else if (partial && (endpoint->tcp.sack_on == 0 || (tcp_rack_enabled == 0 && entry->length == 0))) {
		endpoint->tcp.retransmit_deadline = now;
		endpoint->tcp.retransmit_immediate = TCP_IMMEDIATE_LOSS;
		endpoint->tcp.counters.immediate_resends++;
	} else {
		/* With SACK and RACK off the new oldest is taken for lost: a hole for the SACK resends. */
		if (partial && tcp_rack_enabled == 0)
			entry->lost = 1;
		endpoint->tcp.retransmit_deadline = now + timeout;
	}

	/* The tail loss probe is timed again from this acknowledgement (RFC 8985 section 7.2). */
	tcp_tlp_arm_locked(endpoint, now);
}

/* Drops the retransmission record and wakes senders. */
static void
tcp_retransmit_clear(
	struct tcp_endpoint *endpoint)
{
	struct socket *socket;
	struct tcp_discard packet;
	unsigned long irq;

	/* Takes the queued segment out under the socket lock. */
	socket = &endpoint->tcp.inet.socket;
	irq = spin_lock_irqsave(&socket->lock);

	tcp_retransmit_reset(endpoint, &packet);

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Frees them and lets a blocked sender continue. */
	tcp_discard_free(&packet);
	socket_wake_send(socket);
}

/* Abandons an active connect of a given generation; the caller holds the socket lock. */
static void
tcp_connect_cancel_locked(
	struct tcp_endpoint *endpoint,
	uint32_t generation,
	struct tcp_discard *discard)
{
	struct socket *socket;

	socket = &endpoint->tcp.inet.socket;
	tcp_discard_init(discard);

	/*
	 * The generation check prevents a waiter from cancelling a later
	 * attempt which reused the same socket.
	 */
	if (endpoint->tcp.state != TCP_SYN_SENT ||
	    endpoint->tcp.active_connect_generation != generation)
		return;

	/* Closes the socket and wakes everyone waiting on the attempt. */
	tcp_retransmit_reset(endpoint, discard);
	endpoint->tcp.state = TCP_CLOSED;
	endpoint->tcp.active_connect_generation = 0;
	endpoint->tcp.connect_wait_deadline = 0;
	tcp_forget_peer(endpoint);
	waitq_wake_all(&socket->connect_waitq);
	waitq_wake_all(&socket->send_waitq);
	poll_notify();

	/* Tells the owner of a socket that asked to be told that the connect failed. */
	socket_poll_notify(socket);
}

/*
 * Queues a segment that is retransmitted until acknowledged, and sends it.
 *
 * The segment joins the ring unsent.  When nothing queued before it is
 * still unsent and no other thread is sending, this thread sends it at
 * once from the caller's data; otherwise it waits its turn, sent by the
 * thread sending the ones before it or by the output retry already set for
 * them.  One the device or the pool refuses stays in the ring
 * for the output retry, and the call succeeds: the ring holds the data.
 * One lost for an unresolved neighbour stays sent, as one lost on the
 * wire, for the retransmission timer.  Only a segment that failed for good
 * (no route) while still the last in the ring is taken back, and its error
 * reported; one with others queued after it stays, as a segment lost on
 * the wire, since taking it back would make its writer send its bytes
 * twice.
 */
static int
tcp_send_reliable(
	struct tcp_endpoint *endpoint,
	uint8_t flags,
	const void *data,
	const struct uaccess_pin *pin,
	size_t pin_offset,
	size_t length)
{
	struct packet_buf *copy;
	struct packet_buf *spare;
	struct tcp_pending *entry;
	void *payload;
	void *tail;
	uint32_t sequence;
	uint32_t advance;
	uint64_t now;
	unsigned long irq;
	unsigned slot;
	unsigned sent;
	enum tcp_refusal refusal;
	int room;
	int control;
	int append;
	int nagle;
	int wake;
	int jumbo;
	int owner;
	int retries;
	int deadline_new;
	int alone;
	int held;
	int error;
	uint32_t now_us;
	uint32_t pace_wait_us;
	unsigned copy_flags;
	struct tcp_discard discard;

	/*
	 * Keeps a copy of the payload for retransmission, with room in front
	 * for the headers its first transmission pushes: a jumbo packet for a
	 * payload a standard one cannot hold.  A data segment's copy is held
	 * until the peer has it, which may be long, so it leaves the pool's
	 * reserve to the receive and to what only passes through; a SYN or a
	 * FIN, which carries none, may take one.
	 */
	copy_flags = 0U;
	if (length != 0)
		copy_flags = PACKET_BUF_ALLOC_HOLD;
	copy = packet_buf_alloc_for(TCP_COPY_HEADROOM, length, copy_flags, &error);
	if (copy == NULL) {
		if (error == EMSGSIZE)
			return EMSGSIZE;
		return ENOBUFS;
	}
	payload = packet_buf_append(copy, length);
	if (payload == NULL) {
		packet_buf_free(copy);
		return ENOBUFS;
	}

	/* The payload: from a kernel buffer, or straight from the writer's pinned pages. */
	if (length != 0 && pin != NULL) {
		error = copyin_pinned(pin, pin_offset, payload, length);
		if (error != 0) {
			packet_buf_free(copy);
			return error;
		}
	} else if (length != 0) {
		kern_memcpy(payload, data, length);
	}

	/* SYN and FIN each consume one sequence number. */
	advance = (uint32_t)length;
	if ((flags & (TCP_SYN | TCP_FIN)) != 0)
		advance++;

	/*
	 * The segment joins the queued ones if both the ring and the peer's
	 * advertised window have room for it; the unsent ones count, being
	 * promised to the peer already.  A control segment is always
	 * admitted: refusing a SYN or a FIN for want of window would stall
	 * the connection itself rather than the data on it.
	 */
	irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

	control = (flags & (TCP_SYN | TCP_FIN)) != 0;
	jumbo = tcp_copy_is_jumbo(copy);
	append = !control && length != 0 && length <= tcp_tail_room_locked(endpoint);
	if (!append && (endpoint->tcp.send_count >= endpoint->tcp.send_capacity ||
	    (jumbo && endpoint->tcp.send_jumbo >= TCP_SEND_JUMBO_MAX))) {
		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);
		packet_buf_free(copy);
		return EAGAIN;
	}
	if (!control && length != 0) {
		room = tcp_send_room_locked(endpoint, length) && tcp_send_buffer_room_locked(endpoint, length);
		if (!room) {
			spin_unlock_irqrestore(
			    &endpoint->tcp.inet.socket.lock, irq);
			packet_buf_free(copy);
			return EAGAIN;
		}
	}

	/* A write that finds the sending run out of data starts an application-limited time (draft-ietf-ccwg-bbr section 4.1.2.4). */
	if (length != 0)
		tcp_rate_check_app_limited_locked(endpoint);

	/*
	 * The bytes join the short last entry, which takes them whole (its
	 * copy is put back), or a new entry goes at the end of the ring,
	 * unsent.
	 */
	spare = NULL;
	if (append) {
		slot = tcp_send_slot(endpoint, endpoint->tcp.send_count - 1U);
		entry = &endpoint->tcp.send_queue[slot];
		tail = packet_buf_append(entry->packet, length);
		kern_memcpy(tail, payload, length);
		entry->length = (uint16_t)(entry->length + length);
		entry->advance += advance;
		entry->flags |= flags;
		spare = copy;
		copy = entry->packet;
		jumbo = tcp_copy_is_jumbo(copy);
		sequence = entry->sequence;
		flags = entry->flags;
	} else {
		sequence = endpoint->tcp.send_next;
		slot = tcp_send_slot(endpoint, endpoint->tcp.send_count);
		entry = &endpoint->tcp.send_queue[slot];

		/*
		 * A new entry carries none of the marks of the segment the
		 * slot held before it (resent, lost, SACKed, probe, the time
		 * it was sent and its rate sample): a mark left over would
		 * make the first transmission count as a resend, take its
		 * round-trip sample out, or end a closed window's backoff.
		 *
		 * RFC 6298 section 3: Karn's rule applies to the segment that
		 * was retransmitted.
		 * Procedure referenced: Linux 7.2 net/ipv4/tcp.c
		 * (tcp_skb_entail: a new segment starts with its SACK and
		 * retransmission marks clear).
		 */
		kern_memset(entry, 0, sizeof(*entry));
		entry->packet = copy;
		entry->sequence = sequence;
		entry->advance = advance;
		entry->length = (uint16_t)length;
		entry->payload_offset = (uint16_t)(copy->data - copy->storage);
		entry->flags = flags;
		entry->fresh = 1;
		endpoint->tcp.send_count++;
		endpoint->tcp.send_unsent++;
		if (jumbo)
			endpoint->tcp.send_jumbo++;
	}
	endpoint->tcp.send_next += advance;
	endpoint->tcp.send_bytes += length;

	/* Data queued for its first transmission is counted for net.tcpstats (bytes a short entry took join its segment). */
	if (length != 0) {
		if (!append)
			endpoint->tcp.counters.data_segments_out++;
		endpoint->tcp.counters.data_bytes_out += length;
	}

	/*
	 * Data queued with nothing waiting starts the time TCP_MAXUNACKTIME
	 * measures, a deadline the worker must learn of.
	 */
	deadline_new = 0;
	if (length != 0 && endpoint->tcp.unack_since == 0) {
		endpoint->tcp.unack_since = sched_ticks();
		deadline_new = 1;
	}

	/*
	 * This thread sends the entry itself when it is the only unsent one,
	 * no other thread is sending and Nagle's algorithm does not hold it:
	 * then it keeps its place in the stream.  send_flushing makes this
	 * thread the only one to move the end of what was sent until it gives
	 * it up below.  An entry queued behind a short one Nagle's algorithm
	 * held, which may go now, has the network worker send them.
	 */
	now = sched_ticks();
	owner = 0;
	nagle = tcp_nagle_holds_locked(endpoint);
	alone = 0;
	if (endpoint->tcp.send_unsent == 1U &&
	    endpoint->tcp.send_flushing == 0 &&
	    !nagle)
		alone = 1;

	/* Pacing may hold it back for a while. */
	pace_wait_us = 0;
	if (alone && endpoint->tcp.pace_set != 0) {
		now_us = tcp_now_us();
		pace_wait_us = tcp_pace_wait_us_locked(endpoint, now_us);
	}

	/* TCP Small Queues may hold it back until a device gives some of the connection back. */
	held = 0;
	if (alone && pace_wait_us == 0)
		held = tcp_tsq_holds_locked(endpoint, 0);

	/*
	 * Held by pacing or TCP Small Queues, it waits for the output retry,
	 * which the worker learns of; else this thread sends it.
	 */
	wake = 0;
	if (alone && pace_wait_us != 0) {
		tcp_pace_hold_locked(endpoint, pace_wait_us, now);
		wake = 1;
	} else if (held) {
		tcp_tsq_hold_locked(endpoint, now);
		wake = 1;
	} else if (alone) {
		/* The first segment in flight arms the retransmission timer. */
		sent = tcp_sent_count_locked(endpoint);
		if (sent == 0)
			deadline_new = 1;
		endpoint->tcp.send_flushing = 1;
		tcp_mark_sent_locked(endpoint, now);
		owner = 1;

		/* Its first sending carries CWR after a reaction to ECN marks. */
		flags |= tcp_ecn_cwr_take_locked(endpoint, flags, length, 0);

		/*
		 * The copy carries the first transmission itself; the reference
		 * taken for it keeps the copy while the lock is released, should
		 * an acknowledgement or a reset take the entry meanwhile.
		 */
		packet_buf_ref(copy);
	}

	/* Has the output retry send the unsent entries when no thread is sending them. */
	if (!owner && endpoint->tcp.send_unsent > 1U && endpoint->tcp.send_flushing == 0 &&
	    endpoint->tcp.output_retry_on_pass == 0 && endpoint->tcp.output_retry_deadline == 0) {
		endpoint->tcp.output_retry_on_pass = 1;
		endpoint->tcp.output_retry_deadline = now;
		wake = 1;
	}

	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);

	/* The copy a short entry's bytes were added from goes back to the pool. */
	if (spare != NULL)
		packet_buf_free(spare);

	/* Succeeded: the entry waits behind the unsent ones, for whoever sends them. */
	if (!owner) {
		if (wake)
			net_worker_wakeup();
		return 0;
	}

	/*
	 * Publish the retransmission record before output.  A fast ACK may
	 * then safely retire it, and the timer can never observe an unowned
	 * pointer.  The copy goes out with the headers pushed in front of its
	 * payload, the reference taken above passing to the output.
	 */
	error = tcp_send_segment_carried(endpoint, sequence, flags, copy);
	refusal = tcp_refusal_of(error);
	retries = tcp_refusal_retries(refusal);

	/* Settles what became of the entry, and gives the sending up. */
	tcp_discard_init(&discard);
	irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

	/* The segment refused, lost for a neighbour, or failed for good. */
	if (retries) {
		/*
		 * A segment the device or the pool had no room for is unsent
		 * again, ahead of any queued after it, and the output retry
		 * sends it (a SYN or a FIN too, which no one else would try
		 * again).  net.tcpstats counts the data ones.
		 */
		tcp_unmark_sent_locked(endpoint, copy);
		if (length != 0)
			endpoint->tcp.counters.send_refused++;
		tcp_output_refused_locked(endpoint, refusal, 1, now);
		error = 0;
	} else if (refusal == TCP_REFUSAL_LOST) {
		/* Lost for an unresolved neighbour: the timer resends it, and R2 ends a peer that never answers. */
		error = 0;
	} else if (refusal == TCP_REFUSAL_HARD) {
		/*
		 * A segment that failed for good is taken back while it is the
		 * last in the ring (a connect's SYN without a route reports the
		 * error); with others queued after it, it stays.
		 */
		slot = tcp_send_slot(endpoint, endpoint->tcp.send_count - 1U);
		if (!append && endpoint->tcp.send_unsent == 0 &&
		    endpoint->tcp.send_count != 0 &&
		    endpoint->tcp.send_queue[slot].packet == copy) {
			tcp_discard_add(&discard, copy);
			endpoint->tcp.send_queue[slot].packet = NULL;
			endpoint->tcp.send_count--;
			if (jumbo && endpoint->tcp.send_jumbo != 0)
				endpoint->tcp.send_jumbo--;
			endpoint->tcp.send_bytes -= length;
			endpoint->tcp.send_next = sequence;

			/* A data segment taken back was not queued for net.tcpstats after all: its writer sends the bytes again. */
			if (length != 0) {
				endpoint->tcp.counters.data_segments_out--;
				endpoint->tcp.counters.data_bytes_out -= length;
			}

			/* Nothing in flight is timed. */
			sent = tcp_sent_count_locked(endpoint);
			if (sent == 0) {
				endpoint->tcp.retransmit_deadline = 0;
				endpoint->tcp.retransmit_count = 0;
				endpoint->tcp.retransmit_since = 0;
				endpoint->tcp.retransmit_refused = 0;
				endpoint->tcp.retransmit_immediate = 0;
			}
		} else {
			error = 0;
		}
	}

	/* The sending ends, for the measure of whether the congestion window limits it: one the device took went. */
	tcp_cwnd_validate_locked(endpoint, retries == 0, 0);

	/*
	 * Entries other threads queued while this one was sending are left to
	 * the network worker's next pass, which has a buffer to copy their
	 * payloads into.
	 */
	if (!retries && endpoint->tcp.send_unsent != 0) {
		endpoint->tcp.output_retry_on_pass = 1;
		endpoint->tcp.output_retry_deadline = now;
	}

	/* send_flushing given up: the next sender is whoever finds the first unsent entry. */
	endpoint->tcp.send_flushing = 0;
	tcp_output_retry_settle_locked(endpoint);

	/*
	 * The worker learns of the new deadlines: one this segment armed, or
	 * the output retry's, which it did not count while this thread was
	 * sending.  A segment sent behind others in flight changes neither
	 * (the timer runs from the oldest), so the worker, busy with the
	 * acknowledgements, is not woken once a segment for nothing.
	 */
	if (endpoint->tcp.output_retry_on_pass != 0 || endpoint->tcp.output_retry_deadline != 0 ||
	    endpoint->tcp.persist != 0 || refusal != TCP_REFUSAL_NONE)
		deadline_new = 1;

	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);

	/* Frees the copy taken back, outside the lock. */
	tcp_discard_free(&discard);

	/* The worker learns of a new deadline. */
	if (deadline_new)
		net_worker_wakeup();

	/* Reports a segment taken back for an error that will not pass. */
	if (error != 0)
		return error;

	/* Succeeded: the segment is on its way, or waits in the ring. */
	return 0;
}

/*
 * Tells how a segment the stack could not hand to the device is sent
 * again, from the error its output reported.
 */
static enum tcp_refusal
tcp_refusal_of(
	int error)
{
	/* The device took it. */
	if (error == 0)
		return TCP_REFUSAL_NONE;

	/* A full device queue, which the device's transmit completion empties (ECM, NCM, GENET). */
	if (error == ENOBUFS || error == EBUSY)
		return TCP_REFUSAL_DEVICE;

	/* An empty packet pool, which tells no one when it has packets again. */
	if (error == ENOMEM)
		return TCP_REFUSAL_WAIT;

	/* A neighbour still being resolved: the segment is lost, as on the wire. */
	if (error == EAGAIN)
		return TCP_REFUSAL_LOST;

	/* Any other error does not pass by waiting. */
	return TCP_REFUSAL_HARD;
}

/* Tells whether a segment so refused stays unsent for the output retry. */
static int
tcp_refusal_retries(
	enum tcp_refusal refusal)
{
	/* A full device. */
	if (refusal == TCP_REFUSAL_DEVICE)
		return 1;

	/* An empty pool. */
	if (refusal == TCP_REFUSAL_WAIT)
		return 1;

	/* Succeeded: sent, lost as on the wire, or failed for good, it is the timer's. */
	return 0;
}

/* Gives the ticks after which a refused output is tried again at the latest. */
static uint64_t
tcp_refusal_delay(
	enum tcp_refusal refusal)
{
	uint64_t delay;

	/*
	 * A full device runs the network worker when it has room again, so
	 * its delay only covers a device that does not; the pool tells no
	 * one, so the retry waits rather than spinning.
	 */
	if (refusal == TCP_REFUSAL_DEVICE) {
		delay = kern_ms_to_ticks(TCP_OUTPUT_RETRY_DEVICE_MS);
	} else {
		delay = kern_ms_to_ticks(TCP_SEND_RETRY_MS);
	}

	/* At least one tick, so the retry comes after the pass that set it. */
	if (delay == 0)
		delay = 1;

	/* Succeeded: the delay. */
	return delay;
}

/* Counts the ring's entries handed to the device, under the socket lock. */
static unsigned
tcp_sent_count_locked(
	const struct tcp_endpoint *endpoint)
{
	/* The unsent entries are the last ones of the ring. */
	return endpoint->tcp.send_count - endpoint->tcp.send_unsent;
}

/*
 * Gives the end of what was handed to the device (RFC 9293's SND.NXT),
 * under the socket lock: the first unsent entry's sequence number, or the
 * end of what was queued when every entry was sent.  It is never before
 * SND.UNA: an entry the peer acknowledged a part of is not made unsent
 * again (a go-back-N or a path MTU cut leaves it sent for the timer to
 * resend from SND.UNA).
 */
static uint32_t
tcp_sent_end_locked(
	const struct tcp_endpoint *endpoint)
{
	unsigned slot;

	/* Everything queued was sent. */
	if (endpoint->tcp.send_unsent == 0)
		return endpoint->tcp.send_next;

	/* The first unsent entry, after the ones sent. */
	slot = tcp_send_slot(endpoint, endpoint->tcp.send_count - endpoint->tcp.send_unsent);

	/* Succeeded: what was sent ends where it starts. */
	return endpoint->tcp.send_queue[slot].sequence;
}

/*
 * Marks the first unsent entry as handed to the device, under the socket
 * lock; only the thread that set send_flushing calls it.
 *
 * An entry sent with none in flight before it is the oldest one in flight,
 * so it starts the retransmission timer: an entry that has not left has no
 * timeout to wait, and its first sending is not counted as a resend.
 */
static void
tcp_mark_sent_locked(
	struct tcp_endpoint *endpoint,
	uint64_t now)
{
	struct tcp_pending *entry;
	unsigned sent;
	unsigned slot;
	uint64_t rto;
	uint64_t interval;
	int persist;
	int before;
	uint32_t segment_size;
	uint32_t now_us;
	uint64_t timeout;

	/* What was in flight before it, and the entry itself, the first unsent one. */
	sent = tcp_sent_count_locked(endpoint);
	slot = tcp_send_slot(endpoint, sent);
	entry = &endpoint->tcp.send_queue[slot];

	/*
	 * New data with nothing in flight after an idle longer than the
	 * timeout starts from the initial window again (RFC 5681 section
	 * 4.1); the tick of its first sending is the last one sent.
	 */
	if (entry->fresh != 0 && entry->length != 0) {
		if (sent == 0)
			tcp_idle_restart_locked(endpoint, now);

		/* Remembers when data was last sent. */
		endpoint->tcp.last_send_ticks = now;
	}

	/* It is no longer owed to the device: the end of what was sent moves past it, and takes no more bytes. */
	endpoint->tcp.send_unsent--;
	entry->fresh = 0;
	entry->owed_offset = 0;
	if (sent == 0 && endpoint->tcp.send_count == 1U && endpoint->tcp.send_unsent == 0)
		endpoint->tcp.send_max = entry->sequence + entry->advance;
	before = tcp_sequence_before(endpoint->tcp.send_max, entry->sequence + entry->advance);
	if (before)
		endpoint->tcp.send_max = entry->sequence + entry->advance;

	/* A short data segment is the one Nagle's algorithm waits on until it is acknowledged. */
	segment_size = tcp_segment_size_locked(endpoint);
	if (entry->length != 0 && entry->length < segment_size) {
		endpoint->tcp.send_small_end = entry->sequence + entry->advance;
		endpoint->tcp.send_small_outstanding = 1;
	}

	/* The oldest segment in flight starts the timer afresh, with the connection's timeout, still backed off until a sample. */
	if (sent == 0) {
		rto = tcp_rto_locked(endpoint);
		timeout = tcp_backoff_timeout(rto, endpoint->tcp.rto_backoff);
		endpoint->tcp.retransmit_count = 0;
		endpoint->tcp.retransmit_since = 0;
		endpoint->tcp.retransmit_refused = 0;
		endpoint->tcp.retransmit_immediate = 0;
		endpoint->tcp.retransmit_deadline = now + timeout;
	}

	/*
	 * A segment that goes beyond the window the peer last advertised (a
	 * closed or too small window lets one segment go) is a probe of that
	 * window: the peer refuses it unless the window has
	 * opened, and it is sent again at once when it does.
	 */
	entry->probe = 0;
	if (entry->length != 0 &&
	    entry->sequence + entry->advance - endpoint->tcp.send_unacknowledged > (uint32_t)endpoint->tcp.peer_window)
		entry->probe = 1;

	/*
	 * A probe sent with nothing else in flight starts the persist state:
	 * its next probe is the persist timer's, not a retransmission.
	 */
	persist = 0;
	if (entry->probe != 0 && sent == 0)
		persist = tcp_persist_applies_locked(endpoint);
	if (persist) {
		endpoint->tcp.persist = 1;
		endpoint->tcp.persist_shift = 0;
		interval = tcp_persist_interval_locked(endpoint);
		endpoint->tcp.retransmit_deadline = now + interval;
		endpoint->tcp.persist_shift = 1;
	}

	/* The tail loss probe is timed again from this send (RFC 8985 section 7.2). */
	tcp_tlp_arm_locked(endpoint, now);

	/* In a recovery with PRR, what goes is counted out and is in the network. */
	if (endpoint->tcp.prr_on != 0) {
		endpoint->tcp.prr_out += entry->length;
		endpoint->tcp.prr_pipe += entry->length;
	}

	/* When it goes, and whether it went before (a resend after a rewind gives no sample: Karn); it is not lost now. */
	now_us = tcp_now_us();
	entry->sent_us = now_us;
	entry->tx_order = ++endpoint->tcp.send_order;
	entry->lost = 0;
	if (entry->rewound != 0)
		entry->retransmitted = 1;

	/* What the delivery rate estimation takes from the sending. */
	tcp_rate_sent_locked(endpoint, entry);

	/* A data segment moves the pacing on by its time at the rate. */
	if (entry->length != 0)
		tcp_pace_note_sent_locked(endpoint, entry->length, now_us);
}

/*
 * Takes back the mark of an entry the device or the pool refused, under the
 * socket lock: it is unsent again, first of the unsent entries.
 *
 * packet is the entry's copy, which tells it from another entry put in the
 * same place.  Only the last entry sent can be the caller's, since only the
 * thread that set send_flushing marks entries; when an acknowledgement or a
 * reset has taken it out of the ring meanwhile, nothing changes.
 */
static void
tcp_unmark_sent_locked(
	struct tcp_endpoint *endpoint,
	const struct packet_buf *packet)
{
	uint32_t sent_end;
	int inside;
	unsigned sent;
	unsigned slot;

	/* No entry sent is left: a reset emptied the ring, or an acknowledgement took the entry. */
	sent = tcp_sent_count_locked(endpoint);
	if (sent == 0)
		return;

	/* The last entry sent, which another packet shows is not the caller's. */
	slot = tcp_send_slot(endpoint, sent - 1U);
	if (endpoint->tcp.send_queue[slot].packet != packet)
		return;

	/* It is owed to the device again, ahead of every entry queued after it. */
	endpoint->tcp.send_unsent++;

	/*
	 * A recovery reaches no further than what was sent: a
	 * segment first sent after this is no hole a partial acknowledgement
	 * should resend.
	 */
	sent_end = tcp_sent_end_locked(endpoint);
	if (endpoint->tcp.recovery != 0) {
		inside = tcp_sequence_before(sent_end, endpoint->tcp.recover);
		if (inside)
			endpoint->tcp.recover = sent_end;
	}

	/* With nothing left in flight, nothing is timed. */
	if (sent == 1U) {
		endpoint->tcp.retransmit_deadline = 0;
		endpoint->tcp.retransmit_count = 0;
		endpoint->tcp.retransmit_since = 0;
		endpoint->tcp.retransmit_refused = 0;
		endpoint->tcp.retransmit_immediate = 0;
	}
}

/*
 * Sets the output retry after the device or the pool refused a segment,
 * under the socket lock, keeping a sooner retry already set.
 *
 * A full device is tried again on the network worker's next pass, which
 * its transmit completion runs, and after TCP_OUTPUT_RETRY_DEVICE_MS at the
 * latest; when a retry of the worker sent nothing at all (progressed is 0),
 * the latest is TCP_SEND_RETRY_MS instead, so a device that never completes
 * is not tried every tick.  The pool and an unresolved neighbour are tried
 * again after TCP_SEND_RETRY_MS only.
 */
static void
tcp_output_refused_locked(
	struct tcp_endpoint *endpoint,
	enum tcp_refusal refusal,
	int progressed,
	uint64_t now)
{
	uint64_t delay;
	uint64_t deadline;

	/*
	 * A full device: the next pass, and the latest after it.  The pool:
	 * only after the wait.  The retry is one for the socket, so a pass
	 * already asked for and an earlier deadline already set stand: the retry
	 * serves every refused segment and acknowledgement at the soonest any of
	 * them asked for.
	 */
	if (refusal == TCP_REFUSAL_DEVICE) {
		delay = tcp_refusal_delay(TCP_REFUSAL_DEVICE);
		if (!progressed)
			delay = tcp_refusal_delay(TCP_REFUSAL_WAIT);
		endpoint->tcp.output_retry_on_pass = 1;
	} else {
		delay = tcp_refusal_delay(TCP_REFUSAL_WAIT);
	}

	/* The earlier of the deadline set and this one. */
	deadline = now + delay;
	if (endpoint->tcp.output_retry_deadline == 0 ||
	    deadline < endpoint->tcp.output_retry_deadline)
		endpoint->tcp.output_retry_deadline = deadline;
}

/*
 * Clears the output retry once nothing waits for it, under the socket lock:
 * no unsent entry, no refused tail, no hole a device or the pool would not
 * take and no pending acknowledgement.
 */
static void
tcp_output_retry_settle_locked(
	struct tcp_endpoint *endpoint)
{
	int holds;
	int resends;

	/* A refused tail still waits. */
	if (endpoint->tcp.send_owed != 0)
		return;

	/* So does a hole a device or the pool would not take. */
	resends = tcp_resend_device_waits_locked(endpoint);
	if (resends)
		return;

	/* Unsent entries still wait, unless the one left waits for Nagle's algorithm, which an acknowledgement ends. */
	if (endpoint->tcp.send_unsent > 1U)
		return;
	if (endpoint->tcp.send_unsent == 1U) {
		holds = tcp_nagle_holds_locked(endpoint);
		if (!holds)
			return;
	}

	/* Pending acknowledgements still wait. */
	if (endpoint->tcp.ack_pending != 0)
		return;

	/* Nothing does: the worker has no retry of this socket to wake for. */
	endpoint->tcp.output_retry_on_pass = 0;
	endpoint->tcp.output_retry_deadline = 0;
}

/*
 * Tells whether the output retry of a socket is due now, under the socket
 * lock: something waits for it, no thread is sending the unsent entries
 * already, and the pass or the deadline it waits for has come.
 */
static int
tcp_output_retry_due_locked(
	const struct tcp_endpoint *endpoint,
	uint64_t now)
{
	int resends;

	/* Nothing waits. */
	resends = tcp_resend_device_waits_locked(endpoint);
	if (endpoint->tcp.send_unsent == 0 && endpoint->tcp.ack_pending == 0 && endpoint->tcp.send_owed == 0 && !resends)
		return 0;

	/* A thread is sending the unsent entries; the retry stays for after it. */
	if (endpoint->tcp.send_flushing != 0)
		return 0;

	/* A full device refused, and this is a pass after it. */
	if (endpoint->tcp.output_retry_on_pass != 0)
		return 1;

	/* The deadline has come. */
	if (endpoint->tcp.output_retry_deadline != 0 &&
	    endpoint->tcp.output_retry_deadline <= now)
		return 1;

	/* Succeeded: the retry is not due yet. */
	return 0;
}

/*
 * Sends again what the device or the pool refused, once its retry is due:
 * the pending acknowledgements, then the tails refused after the first
 * piece of an entry, then the unsent entries in order.
 *
 * The network worker calls it for each socket on each pass, with its own
 * buffer for the payloads.  It does not wake the worker when the device
 * refuses again: the device's completion or the deadline brings the next
 * try, so a full device is not tried in a loop.
 */
static void
tcp_output_retry(
	struct tcp_endpoint *endpoint,
	uint8_t *payload,
	uint64_t now)
{
	struct socket *socket;
	unsigned long irq;
	int due;
	int owner;
	int resends;

	/* The socket whose lock guards the ring and the retry. */
	socket = &endpoint->tcp.inet.socket;
	owner = 0;

	/*
	 * Takes the retry when it is due, and with unsent entries, refused
	 * tails or holes the sending of them, under one hold of the lock: a writer queueing meanwhile
	 * leaves its entry to this pass.  A refusal sets the retry again.  A
	 * retry nothing waits for any more is cleared first, so its deadline
	 * cannot keep the worker awake.
	 */
	irq = spin_lock_irqsave(&socket->lock);

	tcp_output_retry_settle_locked(endpoint);
	due = tcp_output_retry_due_locked(endpoint, now);
	if (due) {
		endpoint->tcp.output_retry_on_pass = 0;
		endpoint->tcp.output_retry_deadline = 0;
		resends = tcp_resend_device_waits_locked(endpoint);
		if (endpoint->tcp.send_unsent != 0 || endpoint->tcp.send_owed != 0 || resends) {
			endpoint->tcp.send_flushing = 1;
			owner = 1;
		}
	}

	spin_unlock_irqrestore(&socket->lock, irq);

	/* The retry is not due. */
	if (!due)
		return;

	/* The acknowledgements first: following a data segment, they would not count as duplicates. */
	tcp_send_ack_pending(endpoint);

	/* Then the refused tails, the holes and the unsent entries, oldest first. */
	if (owner)
		tcp_send_unsent(endpoint, payload);
}

/*
 * Hands the refused tails, the holes of a recovery that waited for the
 * device (tcp_sack_resend) and then the unsent entries to the device in
 * order, until none is left or the device or the pool refuses one; the
 * caller has set send_flushing, which this gives up.
 *
 * Each entry is marked sent and its payload copied into payload
 * (TCP_SEGMENT_MAX_JUMBO bytes) under the socket lock, then handed to the device with the lock
 * released: a reset may free the ring's copies meanwhile.  Finding none
 * left and giving up send_flushing happen under one hold of the lock, so an
 * entry a writer queues meanwhile is never left without a sender.
 */
static void
tcp_send_unsent(
	struct tcp_endpoint *endpoint,
	uint8_t *payload)
{
	struct socket *socket;
	struct tcp_pending *entry;
	struct packet_buf *packet;
	unsigned long irq;
	unsigned slot;
	uint32_t sequence;
	size_t length;
	uint8_t flags;
	uint8_t resend;
	uint64_t now;
	uint32_t now_us;
	uint32_t pace_wait_us;
	unsigned output;
	enum tcp_refusal refusal;
	struct packet_buf *tso;
	unsigned count;
	uint8_t tso_flags;
	int tso_refused;
	int progressed;
	int retries;
	int holds;
	int held;
	int fits;
	int went;
	int blocked;
	int error;
	size_t taken;
	struct tcp_pending *owed;
	unsigned position;
	uint32_t start;
	uint32_t end;
	int owed_refused;
	int resends;

	/* The socket whose lock guards the ring and the retry, and nothing sent or held back by the window yet. */
	socket = &endpoint->tcp.inet.socket;
	progressed = 0;
	tso_refused = 0;
	went = 0;
	blocked = 0;
	owed_refused = 0;

	/* Sends each unsent entry in turn, the lock held between them. */
	irq = spin_lock_irqsave(&socket->lock);

	/*
	 * The tails refused after the first piece of a sent entry go first,
	 * in the order of the entries, before any unsent entry, so that the
	 * peer is not left a hole its later segments cannot fill.  One
	 * refused again ends the sending, with the retry set.
	 */
	while (endpoint->tcp.send_owed != 0) {
		/* The first sent entry that owes a tail the peer still lacks. */
		owed = NULL;
		start = 0;
		end = 0;
		for (position = 0; position < tcp_sent_count_locked(endpoint); position++) {
			entry = &endpoint->tcp.send_queue[tcp_send_slot(endpoint, position)];
			if (entry->owed_offset == 0)
				continue;
			start = entry->sequence + entry->owed_offset;
			end = entry->sequence + entry->length;
			entry->owed_offset = 0;

			/* One the peer holds or has acknowledged is owed no more. */
			if (entry->sacked != 0)
				continue;
			if (!tcp_sequence_before(endpoint->tcp.send_unacknowledged, end))
				continue;

			/* What is acknowledged is not sent again. */
			if (tcp_sequence_before(start, endpoint->tcp.send_unacknowledged))
				start = endpoint->tcp.send_unacknowledged;
			owed = entry;
			break;
		}

		/* No entry owes one any more. */
		if (owed == NULL) {
			endpoint->tcp.send_owed = 0;
			break;
		}

		/* Its bytes copied out under the lock; FIN and PSH stay with the tail, CWR went with the first piece. */
		kern_memcpy(payload, owed->packet->storage + owed->payload_offset + (start - owed->sequence), end - start);
		flags = (uint8_t)(owed->flags & ~TCP_CWR);
		owed->sent_us = tcp_now_us();
		owed->tx_order = ++endpoint->tcp.send_order;

		spin_unlock_irqrestore(&socket->lock, irq);

		/* Hands it to the device, cut to the segment size. */
		error = tcp_send_segment_cut(endpoint, start, flags, payload, end - start, TCP_OUTPUT_RETRIED, &taken);
		refusal = tcp_refusal_of(error);
		retries = tcp_refusal_retries(refusal);

		irq = spin_lock_irqsave(&socket->lock);

		/* Some bytes went, so this pass made progress. */
		if (taken != 0)
			progressed = 1;

		/* A refusal again leaves the rest owed, and the unsent entries after it. */
		if (error != 0 && retries) {
			tcp_owe_tail_locked(endpoint, start + (uint32_t)taken, refusal, sched_ticks());
			owed_refused = 1;
			break;
		}
	}

	/* Then the holes a device or the pool would not take, which go before new data; a writer then has the room left. */
	resends = tcp_resend_device_waits_locked(endpoint);
	if (!owed_refused && resends) {
		spin_unlock_irqrestore(&socket->lock, irq);
		tcp_sack_resend(endpoint);
		tcp_recovery_writer_wake(endpoint);
		irq = spin_lock_irqsave(&socket->lock);
	}

	for (;;) {
		/* The tail refused again ends the sending, to keep the order. */
		if (owed_refused)
			break;

		/* Stops when every entry has gone, or at the last one Nagle's algorithm holds. */
		if (endpoint->tcp.send_unsent == 0)
			break;
		if (endpoint->tcp.send_unsent == 1U) {
			holds = tcp_nagle_holds_locked(endpoint);
			if (holds)
				break;
		}

		/*
		 * Or at one the congestion window does not take now: an
		 * acknowledgement sends it, and the window is in use.
		 */
		fits = tcp_unsent_fits_cwnd_locked(endpoint);
		if (!fits) {
			blocked = 1;
			break;
		}

		/* Or at one pacing holds back: the output retry sends it when its time comes. */
		if (endpoint->tcp.pace_set != 0) {
			now_us = tcp_now_us();
			pace_wait_us = tcp_pace_wait_us_locked(endpoint, now_us);
			if (pace_wait_us != 0) {
				tcp_pace_hold_locked(endpoint, pace_wait_us, sched_ticks());
				break;
			}
		}

		/*
		 * Or while the devices hold as much of the connection as TCP
		 * Small Queues lets them: a completion sends it.  A resend of an
		 * entry made unsent again may keep twice as much there.
		 */
		slot = tcp_send_slot(endpoint, endpoint->tcp.send_count - endpoint->tcp.send_unsent);
		resend = endpoint->tcp.send_queue[slot].rewound;
		held = tcp_tsq_holds_locked(endpoint, resend);
		if (held) {
			tcp_tsq_hold_locked(endpoint, sched_ticks());
			break;
		}

		/* The first unsent entry, marked sent and copied out. */
		slot = tcp_send_slot(endpoint, endpoint->tcp.send_count - endpoint->tcp.send_unsent);
		entry = &endpoint->tcp.send_queue[slot];
		packet = entry->packet;
		sequence = entry->sequence;
		flags = entry->flags;
		length = entry->length;
		resend = entry->rewound;
		now = sched_ticks();
		tcp_mark_sent_locked(endpoint, now);
		entry->rewound = 0;

		/* A first sending of data may go ECN-capable, and carries CWR after a reaction to ECN marks. */
		output = 0;
		if (!resend && length != 0)
			output = TCP_OUTPUT_NEW_DATA;

		/* The first segment after a window reduction carries CWR. */
		flags |= tcp_ecn_cwr_take_locked(endpoint, flags, length, resend);

		/*
		 * Full entries sent for the first time, with more after them,
		 * go as one TSO packet when the way's device cuts one: the
		 * entries after this one are marked sent too, each lending its
		 * copy (a reference) to the packet.
		 */
		tso = NULL;
		count = 0;
		if (!resend && !tso_refused)
			tso = tcp_tso_take_locked(endpoint, flags, &count, &tso_flags);

		/* A run of full entries goes as one packet. */
		if (tso != NULL) {
			spin_unlock_irqrestore(&socket->lock, irq);

			/* Hands the packet to the device, which cuts it. */
			error = tcp_output_segment(endpoint, sequence, tso_flags, NULL, 0, tso,
			    TCP_OUTPUT_NEW_DATA | TCP_OUTPUT_RETRIED);
			refusal = tcp_refusal_of(error);
			retries = tcp_refusal_retries(refusal);

			/* Takes the socket lock again to account for what the device did. */
			irq = spin_lock_irqsave(&socket->lock);

			/*
			 * A way that takes no TSO packet now (another device, a
			 * next hop being resolved) has every entry unsent again,
			 * the last first, and sent one by one for the rest of
			 * this call.  A device or pool without room has them
			 * unsent again for the output retry.
			 */
			if (error == EOPNOTSUPP || retries) {
				tcp_tso_unmark_locked(endpoint, sequence, count);
				if (error == EOPNOTSUPP) {
					tso_refused = 1;
					continue;
				}

				/* Counts the segments the device refused and backs the output off. */
				endpoint->tcp.counters.send_refused += count;
				tcp_output_refused_locked(endpoint, refusal, progressed, now);
				break;
			}

			/* In flight, and counted as the segments the device makes of it. */
			went = 1;
			if (error != 0) {
				endpoint->tcp.counters.segment_send_failures++;
			} else {
				endpoint->tcp.counters.segments_out += count;
				endpoint->tcp.counters.tso_frames++;
				if (endpoint->tcp.advertised_window == 0)
					endpoint->tcp.counters.zero_windows_out++;

				/* The segment carried the acknowledgement and the ECN echo that were owed. */
				endpoint->tcp.ack_owed = 0;
				endpoint->tcp.ecn_ce_unacked = 0;
			}

			/* The packet went out, so this pass made progress. */
			progressed = 1;
			continue;
		}

		/*
		 * A payload larger than a segment is never queued (a write
		 * queues at most send_mss bytes a segment); one that were would
		 * be left marked and unsent, for the timer to abandon its
		 * connection.
		 */
		if (length > TCP_SEGMENT_MAX_JUMBO) {
			progressed = 1;
			continue;
		}

		/* Its payload, which the ring's copy may not outlive once the lock is released. */
		if (length != 0)
			kern_memcpy(payload, packet->storage + entry->payload_offset, length);

		spin_unlock_irqrestore(&socket->lock, irq);

		/* Hands it to the device, cut to the segment size. */
		error = tcp_send_segment_cut(endpoint, sequence, flags, payload, length, output | TCP_OUTPUT_RETRIED, &taken);
		refusal = tcp_refusal_of(error);

		/*
		 * A refused entry is unsent again, and the retry set for it
		 * and those after it; net.tcpstats counts the data ones.
		 */
		retries = tcp_refusal_retries(refusal);
		irq = spin_lock_irqsave(&socket->lock);

		/*
		 * The first piece went and a later one was refused: the entry
		 * stays sent and owes the rest to the retry, which goes before
		 * the entries after it.  A later piece lost or failed is as lost
		 * on the wire.
		 */
		if (error != 0 && taken != 0) {
			if (retries) {
				tcp_owe_tail_locked(endpoint, sequence + (uint32_t)taken, refusal, now);
				went = 1;
				progressed = 1;
				break;
			}
			error = 0;
			retries = 0;
		}
		if (retries) {
			tcp_unmark_sent_locked(endpoint, packet);
			slot = tcp_send_slot(endpoint, endpoint->tcp.send_count - endpoint->tcp.send_unsent);
			if (endpoint->tcp.send_unsent != 0 && endpoint->tcp.send_queue[slot].packet == packet)
				endpoint->tcp.send_queue[slot].rewound = resend;
			if (length != 0)
				endpoint->tcp.counters.send_refused++;
			tcp_output_refused_locked(endpoint, refusal, progressed, now);
			break;
		}

		/* One the device took is in flight, for the measure of the congestion window's use. */
		went = 1;

		/* A resend of what a timeout or a Packet Too Big made unsent again is counted so for net.tcpstats. */
		if (error == 0 && resend != 0 && length != 0) {
			endpoint->tcp.counters.retransmit_segments++;
			endpoint->tcp.counters.retransmit_bytes += length;
		}

		/*
		 * One that went, or was lost for an unresolved neighbour, or
		 * failed for good, is the timer's now.  Each of the others lost
		 * the same way asks ARP once more, at most a ring of them; the
		 * timer's backoff spaces the asking after that.
		 */
		progressed = 1;
	}

	/* The sending ends, for the measure of whether the congestion window limits it. */
	tcp_cwnd_validate_locked(endpoint, went, blocked);

	/* Gives the sending up with nothing more to do now. */
	endpoint->tcp.send_flushing = 0;
	tcp_output_retry_settle_locked(endpoint);

	spin_unlock_irqrestore(&socket->lock, irq);
}

/*
 * Extends the sending of the entry just marked sent (the caller's, its
 * flags with any CWR taken) to a TSO packet, under the socket lock: when
 * the way's device cuts one, the entry is full-size and sent for the
 * first time, and at least the entry after it may go now, those entries
 * are marked sent too and lent to a new packet (a reference on each
 * copy), which is returned with the count of entries and the flags of its
 * header.  NULL when they go one by one, nothing more marked.
 *
 * Each entry after the first is new data no larger than a segment, within
 * the peer's window, the congestion window and the device's limits; one
 * that is shorter or carries FIN ends the packet.  FIN and PSH go on the
 * header for its last segment (the device keeps them there only), CWR
 * only with a device that keeps it on the first segment
 * (NET_DEVICE_CAP_TSO_ECN), and none under Accurate ECN without one,
 * whose ACE counter lies in the flags.  The packet is at most what pacing
 * sends in TCP_PACE_QUANTUM_US, or without pacing the congestion window
 * over TCP_TSO_CWND_DIVISOR, and never under TCP_TSO_SEGMENTS_MIN
 * segments.  A test kernel never builds one.
 *
 * Procedure referenced: Linux 7.2 net/ipv4/tcp_output.c (tcp_tso_autosize:
 * the size from the pacing rate, with a floor of segments).
 */
static struct packet_buf *
tcp_tso_take_locked(
	struct tcp_endpoint *endpoint,
	uint8_t flags,
	unsigned *count,
	uint8_t *tso_flags)
{
	struct tcp_pending *entry;
	struct packet_buf *packet;
	struct packet_buf_frag *frags;
	uintptr_t area;
	uint64_t paced;
	uint64_t now;
	uint32_t interval;
	uint32_t bytes;
	uint32_t limit;
	uint32_t floor;
	uint32_t mss;
	unsigned segments;
	unsigned sent;
	unsigned slot;
	unsigned taken;
	uint8_t push;
	int fits;
	int error;
	int ipv6;
	unsigned long generation;

	/* Starts with no segment taken and no TSO flags. */
	*count = 0;
	*tso_flags = 0;

	/* A test kernel sends every segment on its own, for its loss rules. */
	if (CONFIG_TCP_TEST_LOSS)
		return NULL;

	/* Only an IPv4 connection with a way kept for its segments. */
	ipv6 = inet_socket_speaks_ipv6(&endpoint->tcp.inet);
	if (ipv6)
		return NULL;

	/* Needs a kept way. */
	if (endpoint->tcp.route_cached == 0)
		return NULL;

	/* The kept way is still current. */
	generation = route_generation();
	if (endpoint->tcp.route_generation_seen != generation)
		return NULL;

	/* The device on it cuts TSO packets. */
	if (endpoint->tcp.route_tso_bytes <= TCP_TSO_HEADER_BOUND || endpoint->tcp.route_tso_segments < 2U)
		return NULL;

	/* Another entry waits, and the flags allow one: no CWR or Accurate ECN unless the device keeps CWR first. */
	if (endpoint->tcp.send_unsent == 0)
		return NULL;

	/* CWR and Accurate ECN stay out unless the device keeps CWR first. */
	if (endpoint->tcp.route_tso_ecn == 0 &&
	    ((flags & TCP_CWR) != 0 || endpoint->tcp.ecn_on == TCP_ECN_STATE_ACCURATE))
		return NULL;
	if ((flags & (TCP_SYN | TCP_FIN | TCP_RST)) != 0)
		return NULL;

	/* The entry just marked: a full one, not a probe. */
	sent = tcp_sent_count_locked(endpoint);
	if (sent == 0)
		return NULL;

	/* The last sent entry, which the run extends. */
	slot = tcp_send_slot(endpoint, sent - 1U);
	entry = &endpoint->tcp.send_queue[slot];
	mss = tcp_segment_size_locked(endpoint);
	if (entry->length != mss || entry->probe != 0)
		return NULL;

	/* The payload the device and an IPv4 length take beside the headers. */
	limit = endpoint->tcp.route_tso_bytes - TCP_TSO_HEADER_BOUND;
	if (limit > TCP_TSO_IPV4_TOTAL_MAX - (TCP_TSO_HEADER_BOUND - 14U))
		limit = TCP_TSO_IPV4_TOTAL_MAX - (TCP_TSO_HEADER_BOUND - 14U);

	/* What pacing sends in its quantum, or a share of the window without it, never under the floor. */
	floor = TCP_TSO_SEGMENTS_MIN * mss;
	interval = tcp_pace_interval_us_locked(endpoint, mss);
	if (interval != 0) {
		paced = (uint64_t)mss * TCP_PACE_QUANTUM_US / interval;
		if (paced < floor)
			paced = floor;

		/* The pacing quantum bounds the run. */
		if (paced < limit)
			limit = (uint32_t)paced;
	} else if (endpoint->tcp.cwnd != 0) {
		bytes = endpoint->tcp.cwnd / TCP_TSO_CWND_DIVISOR;
		if (bytes < floor)
			bytes = floor;

		/* The window bounds the run. */
		if (bytes < limit)
			limit = bytes;
	}

	/* The most segments, which the device and a packet's fragments bound. */
	segments = endpoint->tcp.route_tso_segments;
	if (segments > PACKET_BUF_FRAGS_MAX)
		segments = PACKET_BUF_FRAGS_MAX;

	/* The next entry may go with it, or nothing is taken. */
	slot = tcp_send_slot(endpoint, endpoint->tcp.send_count - endpoint->tcp.send_unsent);
	fits = tcp_tso_entry_fits_locked(endpoint, &endpoint->tcp.send_queue[slot], mss, mss, limit);
	if (!fits)
		return NULL;

	/* The packet of the headers, whose storage ends with the fragments' array. */
	packet = packet_buf_alloc_for(TCP_COPY_HEADROOM, 0, 0, &error);
	if (packet == NULL)
		return NULL;

	/* Places the fragment array at the end of the storage. */
	area = (uintptr_t)(packet->storage + packet->capacity - PACKET_BUF_FRAGS_MAX * sizeof(*frags));
	area &= ~(uintptr_t)(sizeof(void *) - 1U);
	frags = (struct packet_buf_frag *)area;

	/* The entry marked by the caller lends its payload first. */
	frags[0].packet = entry->packet;
	frags[0].offset = entry->payload_offset;
	frags[0].length = entry->length;
	packet_buf_ref(entry->packet);
	taken = 1;
	bytes = entry->length;
	push = (uint8_t)(flags & TCP_PSH);

	/* Then each entry after it that may go, marked sent in turn, until a short one or a FIN. */
	now = sched_ticks();
	while (taken < segments && endpoint->tcp.send_unsent != 0) {
		slot = tcp_send_slot(endpoint, endpoint->tcp.send_count - endpoint->tcp.send_unsent);
		entry = &endpoint->tcp.send_queue[slot];
		fits = tcp_tso_entry_fits_locked(endpoint, entry, mss, bytes, limit);
		if (!fits)
			break;

		/* Takes the entry into the packet's fragments. */
		tcp_mark_sent_locked(endpoint, now);
		entry->rewound = 0;
		frags[taken].packet = entry->packet;
		frags[taken].offset = entry->payload_offset;
		frags[taken].length = entry->length;
		packet_buf_ref(entry->packet);
		taken++;
		bytes += entry->length;
		push |= (uint8_t)(entry->flags & TCP_PSH);

		/* A short entry or a FIN is the last segment. */
		if (entry->length < mss || (entry->flags & TCP_FIN) != 0) {
			flags |= (uint8_t)(entry->flags & TCP_FIN);
			break;
		}
	}

	/* Succeeded: the packet with its fragments, the header's flags with FIN and PSH for the last segment. */
	packet->flags |= PACKET_BUF_TX_TSO;
	packet->gso_size = (uint16_t)mss;
	packet->frag_count = (uint16_t)taken;
	packet->frags = frags;
	*count = taken;
	*tso_flags = (uint8_t)((flags & ~TCP_PSH) | push);
	return packet;
}

/*
 * Tells whether the first unsent entry may join a TSO packet of bytes
 * payload bytes so far, under the socket lock: new data no larger than a
 * segment (mss) and no SYN, within limit, the peer's window (it would be
 * no probe), the congestion window, and not held by Nagle's algorithm.
 */
static int
tcp_tso_entry_fits_locked(
	const struct tcp_endpoint *endpoint,
	const struct tcp_pending *entry,
	uint32_t mss,
	uint32_t bytes,
	uint32_t limit)
{
	uint32_t edge;
	int holds;
	int fits;

	/* New data of at most a segment, within the packet's limit. */
	if (entry->rewound != 0 || entry->length == 0 || entry->length > mss ||
	    (entry->flags & (TCP_SYN | TCP_RST)) != 0)
		return 0;
	if (bytes + entry->length > limit)
		return 0;

	/* Within the window the peer advertised, so not a probe of it. */
	edge = entry->sequence + entry->advance - endpoint->tcp.send_unacknowledged;
	if (edge > (uint32_t)endpoint->tcp.peer_window)
		return 0;

	/* Not the last entry, short, that Nagle's algorithm holds. */
	if (endpoint->tcp.send_unsent == 1U) {
		holds = tcp_nagle_holds_locked(endpoint);
		if (holds)
			return 0;
	}

	/* Within the congestion window with what is in flight. */
	fits = tcp_unsent_fits_cwnd_locked(endpoint);
	if (!fits)
		return 0;

	/* Succeeded: it may join. */
	return 1;
}

/*
 * Makes the entries of a TSO packet the device or the way refused unsent
 * again, the last first, under the socket lock: count entries from
 * sequence, as far as they are still the last ones sent (an
 * acknowledgement cannot have taken them, a reset may have emptied the
 * ring).
 */
static void
tcp_tso_unmark_locked(
	struct tcp_endpoint *endpoint,
	uint32_t sequence,
	unsigned count)
{
	const struct tcp_pending *entry;
	unsigned index;
	unsigned sent;
	unsigned slot;
	int before;

	/* Each in turn from the last one sent, while it is one of the packet's. */
	for (index = 0; index < count; index++) {
		sent = tcp_sent_count_locked(endpoint);
		if (sent == 0)
			return;

		/* The last sent entry. */
		slot = tcp_send_slot(endpoint, sent - 1U);
		entry = &endpoint->tcp.send_queue[slot];
		before = tcp_sequence_before(entry->sequence, sequence);
		if (before)
			return;

		/* Takes the entry off the sent ones. */
		tcp_unmark_sent_locked(endpoint, entry->packet);
	}
}

/*
 * Sends the pure acknowledgements the device or the pool refused before.
 *
 * While receive_next stands they are duplicates, sent as many as were
 * refused (at most TCP_ACK_PENDING_MAX), each of which the peer counts
 * towards its fast retransmit; once it has moved, one acknowledges all of
 * them.  Called by the output retry of the network worker, it leaves a
 * refusal to the next retry rather than waking the worker.
 */
static void
tcp_send_ack_pending(
	struct tcp_endpoint *endpoint)
{
	struct socket *socket;
	unsigned long irq;
	uint32_t sequence;
	uint32_t receive_next;
	unsigned count;
	unsigned sent;
	unsigned total;
	uint64_t now;
	enum tcp_refusal refusal;
	int progressed;
	int retries;
	int error;

	/* The socket whose lock guards the ring and the retry. */
	socket = &endpoint->tcp.inet.socket;

	/* Takes the pending acknowledgements, and the sequence number they carry. */
	irq = spin_lock_irqsave(&socket->lock);

	count = endpoint->tcp.ack_pending;
	receive_next = endpoint->tcp.ack_pending_receive_next;
	if (count != 0 && receive_next != endpoint->tcp.receive_next) {
		count = 1;
		receive_next = endpoint->tcp.receive_next;
	}

	/* They are this call's now, sent at the end of what was sent. */
	endpoint->tcp.ack_pending = 0;
	sequence = tcp_sent_end_locked(endpoint);

	spin_unlock_irqrestore(&socket->lock, irq);

	/* None was pending. */
	if (count == 0)
		return;

	/* Sends them one by one until the device or the pool refuses one; one lost otherwise is lost as on the wire. */
	refusal = TCP_REFUSAL_NONE;
	retries = 0;
	for (sent = 0; sent < count; sent++) {
		error = tcp_send_segment_news(endpoint, sequence, TCP_ACK, NULL, 0, TCP_OUTPUT_RETRIED);
		refusal = tcp_refusal_of(error);
		retries = tcp_refusal_retries(refusal);
		if (retries)
			break;
	}

	/* Every one went, or is lost for good. */
	if (!retries)
		return;

	/*
	 * The ones not sent are pending again, joined to any refused
	 * meanwhile of the same receive_next; a newer receive_next refused
	 * meanwhile stands for them.
	 */
	now = sched_ticks();
	irq = spin_lock_irqsave(&socket->lock);

	/* A connection closed meanwhile owes the peer nothing. */
	if (endpoint->tcp.state == TCP_CLOSED) {
		spin_unlock_irqrestore(&socket->lock, irq);
		return;
	}

	/* The ones not sent join the pending ones, or stand for them. */
	if (endpoint->tcp.ack_pending == 0) {
		endpoint->tcp.ack_pending = count - sent;
		endpoint->tcp.ack_pending_receive_next = receive_next;
	} else if (endpoint->tcp.ack_pending_receive_next == receive_next) {
		total = endpoint->tcp.ack_pending + count - sent;
		if (total > TCP_ACK_PENDING_MAX)
			total = TCP_ACK_PENDING_MAX;
		endpoint->tcp.ack_pending = total;
	}

	/* The retry for them, later when this retry sent nothing at all. */
	progressed = 0;
	if (sent != 0)
		progressed = 1;
	tcp_output_refused_locked(endpoint, refusal, progressed, now);

	spin_unlock_irqrestore(&socket->lock, irq);
}

/*
 * Sends a pure acknowledgement of what this end has received, with the
 * window as it now stands.
 *
 * Its sequence number is the end of what was sent (RFC 9293's SND.NXT): a
 * peer whose window is closed takes a segment at that number only.  One
 * the device or the pool refuses is kept to be sent again by the output
 * retry, and the network worker woken to wait for it.
 * duplicate is 1 for the acknowledgement of a segment that came ahead of a
 * gap, which a peer's fast retransmit counts: up to TCP_ACK_PENDING_MAX of
 * those are kept for one receive_next.  Any other (a window update, a
 * challenge, an answer to an old segment) is kept as one, since repeating
 * it would look like duplicates to the peer.  Once
 * receive_next has moved, one says all of them; one that goes with a newer
 * receive_next than the pending ones says all of them too, and they are
 * dropped.  A connection closed meanwhile keeps none.
 */
static int
tcp_send_ack(
	struct tcp_endpoint *endpoint,
	int duplicate)
{
	int error;

	/* Sends the acknowledgement whatever it tells. */
	error = tcp_send_ack_news(endpoint, duplicate, 0);
	if (error != 0)
		return error;

	/* Succeeded: the acknowledgement went. */
	return 0;
}

/*
 * Sends a pure acknowledgement as tcp_send_ack does; with news_only (a
 * reader's window update), not when it would repeat the last segment's
 * acknowledgement and window (EALREADY, nothing kept to send again).
 */
static int
tcp_send_ack_news(
	struct tcp_endpoint *endpoint,
	int duplicate,
	int news_only)
{
	struct socket *socket;
	unsigned long irq;
	uint32_t sequence;
	uint64_t now;
	unsigned output;
	enum tcp_refusal refusal;
	int retries;
	int error;

	/* The socket whose lock guards the ring and the retry. */
	socket = &endpoint->tcp.inet.socket;

	/* The end of what was sent. */
	irq = spin_lock_irqsave(&socket->lock);

	sequence = tcp_sent_end_locked(endpoint);

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Hands it to the device, unless it would tell nothing new; a refused one is kept for the output retry. */
	output = TCP_OUTPUT_RETRIED;
	if (news_only)
		output |= TCP_OUTPUT_NEWS_ONLY;

	/* Sends the acknowledgement. */
	error = tcp_send_segment_news(endpoint, sequence, TCP_ACK, NULL, 0, output);
	if (error == EALREADY)
		return error;
	refusal = tcp_refusal_of(error);
	retries = tcp_refusal_retries(refusal);

	/* A connection closed meanwhile owes the peer nothing. */
	now = sched_ticks();
	irq = spin_lock_irqsave(&socket->lock);

	if (endpoint->tcp.state == TCP_CLOSED)
		retries = 0;

	/* Keeps a refused one for the output retry, or drops the pending ones a newer one covers. */
	if (retries) {
		if (endpoint->tcp.ack_pending != 0 &&
		    endpoint->tcp.ack_pending_receive_next == endpoint->tcp.receive_next) {
			if (duplicate && endpoint->tcp.ack_pending < TCP_ACK_PENDING_MAX)
				endpoint->tcp.ack_pending++;
		} else {
			endpoint->tcp.ack_pending = 1;
			endpoint->tcp.ack_pending_receive_next = endpoint->tcp.receive_next;
		}

		/* The retry for it. */
		tcp_output_refused_locked(endpoint, refusal, 1, now);
	} else if (error == 0 &&
	    endpoint->tcp.ack_pending != 0 &&
	    endpoint->tcp.ack_pending_receive_next != endpoint->tcp.receive_next) {
		endpoint->tcp.ack_pending = 0;
		tcp_output_retry_settle_locked(endpoint);
	}

	spin_unlock_irqrestore(&socket->lock, irq);

	/* A refused one: the worker learns of the retry's deadline. */
	if (retries) {
		net_worker_wakeup();
		return error;
	}

	/* Reports an acknowledgement lost for good. */
	if (error != 0)
		return error;

	/* Succeeded: the device has it. */
	return 0;
}

/* Binds a socket to a local address and port. */
static int
tcp_bind(
	struct socket *socket,
	const struct sockaddr *address,
	socklen_t length)
{
	struct tcp_endpoint *endpoint;
	int error;
	unsigned long irq;
	unsigned long socket_irq;

	/* A socket binds only once. */
	endpoint = tcp_endpoint(socket);
	if ((endpoint->tcp.inet.inet_flags & INET_SOCKET_BOUND) != 0)
		return EINVAL;

	/* Records the reuse option in force at bind time. */
	socket_irq = spin_lock_irqsave(&socket->lock);

	endpoint->tcp.inet.bind_reuse_address = socket->reuse_address;

	spin_unlock_irqrestore(&socket->lock, socket_irq);

	error = inet_socket_bind(&endpoint->tcp.inet, address, length);
	if (error != 0)
		return error;

	/* Allocates a port for zero, or checks the requested one. */
	irq = spin_lock_irqsave(&tcp_registry_lock);

	if (endpoint->tcp.inet.local_port == 0)
		error = tcp_allocate_port_locked(endpoint);
	else if (tcp_port_in_use(endpoint, 0))
		error = EADDRINUSE;
	if (error != 0) {
		endpoint->tcp.inet.local_address = 0;
		kern_memset(&endpoint->tcp.inet.local6, 0, sizeof(endpoint->tcp.inet.local6));
		endpoint->tcp.inet.mapped = 0;
		endpoint->tcp.inet.local_port = 0;
		endpoint->tcp.inet.ifindex = 0;
		endpoint->tcp.inet.bind_reuse_address = 0;
		endpoint->tcp.inet.inet_flags &= ~INET_SOCKET_BOUND;
	}

	spin_unlock_irqrestore(&tcp_registry_lock, irq);

	/* Reports why the bind failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Puts a bound socket into the listening state. */
static int
tcp_listen(
	struct socket *socket,
	int backlog)
{
	struct tcp_endpoint *endpoint;
	struct tcp_endpoint *other;
	unsigned long irq;
	int conflict;

	endpoint = tcp_endpoint(socket);
	conflict = 0;

	/* Listening again is harmless; listening on a connection is not. */
	if (endpoint->tcp.state != TCP_CLOSED) {
		if (endpoint->tcp.state == TCP_LISTEN)
			return 0;
		return EISCONN;
	}

	if ((endpoint->tcp.inet.inet_flags & INET_SOCKET_BOUND) == 0 ||
	    endpoint->tcp.inet.local_port == 0)
		return EDESTADDRREQ;

	/* Clamps the backlog. */
	if (backlog < 0)
		backlog = 0;
	if ((unsigned)backlog > TCP_LISTEN_BACKLOG_MAX)
		backlog = TCP_LISTEN_BACKLOG_MAX;

	/* No other listener may cover the same local address. */
	irq = spin_lock_irqsave(&tcp_registry_lock);

	for (other = tcp_sockets; other != NULL; other = other->next) {
		if (other != endpoint &&
		    other->tcp.state == TCP_LISTEN &&
		    inet_socket_local_conflict(&other->tcp.inet, 0,
		    &endpoint->tcp.inet, 0)) {
			conflict = 1;
			break;
		}
	}

	if (!conflict) {
		if (backlog == 0)
			endpoint->tcp.listen_backlog = 1U;
		else
			endpoint->tcp.listen_backlog = (unsigned)backlog;
		endpoint->tcp.state = TCP_LISTEN;
	}

	spin_unlock_irqrestore(&tcp_registry_lock, irq);

	/* Reports the listen result. */
	if (conflict)
		return EADDRINUSE;
	return 0;
}

/* Takes the next established child off a listener. */
static int
tcp_accept(
	struct socket *socket,
	struct socket **result,
	struct sockaddr *address,
	socklen_t *length,
	unsigned io_flags)
{
	struct tcp_endpoint *listener;
	struct tcp_socket *accepted;
	struct thread *thread;
	unsigned long irq;
	int error;
	uint64_t sequence;

	listener = tcp_endpoint(socket);
	thread = thread_current();

	/* Rejects a missing result or a socket that is not listening. */
	if (result == NULL)
		return EINVAL;
	irq = spin_lock_irqsave(&socket->lock);

	if (listener->tcp.state != TCP_LISTEN) {
		spin_unlock_irqrestore(&socket->lock, irq);
		return EINVAL;
	}

	/* Waits for a child unless the accept must not block. */
	while (listener->tcp.accept_head == NULL) {
		if ((io_flags & SOCKET_IO_NONBLOCK) != 0 || thread == NULL) {
			spin_unlock_irqrestore(&socket->lock, irq);
			return EAGAIN;
		}

		if (signal_pending_unblocked(thread)) {
			spin_unlock_irqrestore(&socket->lock, irq);
			return EINTR;
		}

		sequence = waitq_sequence(&socket->accept_waitq);
		error = waitq_sleep(&socket->accept_waitq, &socket->lock, sequence,
		    0, WAITQ_INTERRUPTIBLE);
		if (error == EINTR) {
			spin_unlock_irqrestore(&socket->lock, irq);
			return EINTR;
		}

		if (socket->error != 0) {
			error = socket->error;
			socket->error = 0;
			spin_unlock_irqrestore(&socket->lock, irq);
			return error;
		}
	}

	/* Reports the peer and dequeues the child. */
	accepted = listener->tcp.accept_head;
	if (address != NULL && length != NULL) {
		error = inet_socket_getpeername(&accepted->inet, address, length);
		if (error != 0) {
			spin_unlock_irqrestore(&socket->lock, irq);
			return error;
		}
	}

	listener->tcp.accept_head = accepted->queue_next;
	if (listener->tcp.accept_head == NULL)
		listener->tcp.accept_tail = NULL;
	if (listener->tcp.accept_count != 0)
		listener->tcp.accept_count--;
	accepted->queue_next = NULL;
	accepted->listener = NULL;
	*result = &accepted->inet.socket;

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Reports the accepted socket. */
	return 0;
}

/*
 * Starts an active open: records the peer, takes a local port, sets the
 * connection's options and sends the SYN, with Fast Open's request or
 * cookie when the socket set TCP_FASTOPEN, and up to data_length bytes of
 * data in it when a cookie lets them go (tcp_fastopen_sendto).  Gives the
 * attempt's generation in *started.
 */
static int
tcp_connect_start(
	struct tcp_endpoint *endpoint,
	const struct sockaddr *address,
	socklen_t length,
	const void *data,
	size_t data_length,
	uint32_t *started)
{
	struct socket *socket;
	struct thread *thread;
	struct tcp_discard cancelled;
	uint8_t cookie[TCP_FASTOPEN_MAX_COOKIE_LEN];
	uint8_t cookie_length;
	uint32_t generation;
	uint32_t server_mss;
	uint32_t own_mss;
	unsigned long irq;
	unsigned attempt;
	size_t syn_length;
	int fastopen;
	int usable;
	int duplicate;
	int error;

	/* Starts with the socket, the calling thread, an empty discard list and no server size. */
	socket = &endpoint->tcp.inet.socket;
	thread = thread_current();
	tcp_discard_init(&cancelled);
	server_mss = 0;

	/* Only a closed socket can start connecting. */
	irq = spin_lock_irqsave(&socket->lock);

	if (endpoint->tcp.state == TCP_SYN_SENT)
		error = EALREADY;
	else if (endpoint->tcp.state != TCP_CLOSED)
		error = EISCONN;
	else
		error = 0;

	spin_unlock_irqrestore(&socket->lock, irq);

	if (error != 0)
		return error;

	/* Records the peer and takes a local port when unbound. */
	error = inet_socket_connect(&endpoint->tcp.inet, address, length);
	if (error != 0)
		return error;
	if (endpoint->tcp.inet.remote_port == 0) {
		tcp_forget_peer(endpoint);
		return EADDRNOTAVAIL;
	}

	if (endpoint->tcp.inet.local_port == 0) {
		error = tcp_allocate_port(endpoint);
		if (error != 0) {
			tcp_forget_peer(endpoint);
			return error;
		}
	} else {
		/* Refuses a bound socket the four-tuple of another connection. */
		irq = spin_lock_irqsave(&tcp_registry_lock);

		duplicate = tcp_connection_duplicate_locked(endpoint);

		spin_unlock_irqrestore(&tcp_registry_lock, irq);

		if (duplicate) {
			tcp_forget_peer(endpoint);
			return EADDRINUSE;
		}
	}

	/*
	 * Settles this end's address before the initial sequence number,
	 * which is hashed from it, is chosen.
	 */
	tcp_connect_source(endpoint);

	/*
	 * Fast Open (RFC 7413 section 4.2): a socket that set TCP_FASTOPEN,
	 * while net.tcp.fastopen allows the client, asks for a cookie; with
	 * data to send and a cookie known for the server, the SYN carries the
	 * cookie and as much of the data as the server's segment size, less
	 * the SYN's options, and this end's route let it.
	 */
	irq = spin_lock_irqsave(&socket->lock);

	fastopen = endpoint->tcp.tfo_on != 0 && (tcp_fastopen_mode & TCP_FASTOPEN_CLIENT) != 0;

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Looks up the cookie and the size the server gave before, when the SYN may carry data. */
	cookie_length = 0;
	syn_length = 0;
	usable = 0;
	if (fastopen && data_length != 0)
		usable = tcp_fastopen_cache_lookup(endpoint, cookie, &cookie_length, &server_mss);

	/* Uses the cached cookie and the server's segment size. */
	if (usable) {
		own_mss = tcp_fastopen_own_mss(endpoint);
		if (server_mss == 0 || server_mss > own_mss)
			server_mss = own_mss;

		/* Sizes the data the SYN may carry beside its options. */
		syn_length = data_length;
		if (server_mss <= TCP_OPTIONS_MAX)
			syn_length = 0;
		else if (syn_length > server_mss - TCP_OPTIONS_MAX)
			syn_length = server_mss - TCP_OPTIONS_MAX;
	}

	/* Starts a new attempt with a fresh generation and sequence space. */
	irq = spin_lock_irqsave(&socket->lock);

	endpoint->tcp.connect_generation++;
	if (endpoint->tcp.connect_generation == 0)
		endpoint->tcp.connect_generation++;
	generation = endpoint->tcp.connect_generation;
	endpoint->tcp.active_connect_generation = generation;
	endpoint->tcp.connect_wait_deadline = 0;

	/*
	 * The initial sequence number, from the clock and the four-tuple:
	 * a later attempt, or a later connection of the same four-tuple,
	 * starts past this one.
	 */
	endpoint->tcp.send_next = tcp_initial_sequence(endpoint);
	endpoint->tcp.send_unacknowledged = endpoint->tcp.send_next;
	endpoint->tcp.state = TCP_SYN_SENT;

	/* A new peer's way is looked up afresh. */
	endpoint->tcp.route_cached = 0;

	/* The SYN offers window scaling; the SYN-ACK says whether the peer takes it. */
	endpoint->tcp.wscale_offered = 1;
	endpoint->tcp.wscale_on = 0;
	endpoint->tcp.peer_wscale = 0;
	endpoint->tcp.receive_wscale = TCP_RECEIVE_WSCALE;

	/* And selective acknowledgements; the SYN-ACK says whether the peer takes them. */
	endpoint->tcp.sack_offered = 1;
	endpoint->tcp.sack_on = 0;
	endpoint->tcp.sack_recent_set = 0;
	endpoint->tcp.dsack_pending = 0;

	/* And timestamps while net.tcp.timestamps is on, at the four-tuple's offset; likewise. */
	endpoint->tcp.ts_offered = (uint8_t)(tcp_timestamps_enabled != 0);
	endpoint->tcp.ts_on = 0;
	endpoint->tcp.ts_recent = 0;
	endpoint->tcp.ts_recent_ticks = 0;
	endpoint->tcp.ts_offset = tcp_timestamp_offset(endpoint);
	atomic_store_release(&endpoint->tcp.ts_last_sent, tcp_timestamp_now(endpoint));
	endpoint->tcp.eifel_state = TCP_EIFEL_NONE;

	/* And ECN as net.tcp.ecn asks: RFC 3168's or Accurate ECN; the SYN-ACK says what the peer agrees. */
	endpoint->tcp.ecn_mode = TCP_ECN_OFF;
	if (tcp_ecn_mode == TCP_ECN_ON || tcp_ecn_mode == TCP_ECN_ACCURATE)
		endpoint->tcp.ecn_mode = (uint8_t)tcp_ecn_mode;

	/* No ECN is in use until the handshake settles it. */
	endpoint->tcp.ecn_on = TCP_ECN_STATE_NONE;

	/* A new connection measures its own round trip. */
	tcp_rtt_forget_locked(endpoint);

	/*
	 * Fast Open's option: the cookie (under the shared key, SipHash-2-4 of
	 * it, as FreeBSD sends it) when the SYN carries data, else a request.
	 */
	endpoint->tcp.tfo_option = (uint8_t)fastopen;
	endpoint->tcp.tfo_cookie_length = 0;
	endpoint->tcp.tfo_syn_data = (uint8_t)(syn_length != 0);
	endpoint->tcp.tfo_mss = server_mss;
	if (syn_length != 0 && endpoint->tcp.tfo_psk_set != 0) {
		tcp_siphash24(endpoint->tcp.tfo_psk, cookie, cookie_length, endpoint->tcp.tfo_cookie);
		endpoint->tcp.tfo_cookie_length = (uint8_t)TCP_FASTOPEN_COOKIE_BYTES;
	} else if (syn_length != 0) {
		kern_memcpy(endpoint->tcp.tfo_cookie, cookie, cookie_length);
		endpoint->tcp.tfo_cookie_length = cookie_length;
	}

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Sends the SYN, retrying a few times when buffers are short. */
	for (attempt = 0; attempt < 4U; attempt++) {
		error = tcp_send_reliable(endpoint, TCP_SYN, data, NULL, 0, syn_length);
		if (error == 0)
			break;
		if (error != EAGAIN && error != EBUSY && error != ENOBUFS) {
			irq = spin_lock_irqsave(&socket->lock);
			tcp_connect_cancel_locked(endpoint, generation, &cancelled);
			spin_unlock_irqrestore(&socket->lock, irq);
			tcp_discard_free(&cancelled);
			return error;
		}

		if (thread != NULL)
			sched_sleep(sched_ticks() +
			    kern_ms_to_ticks(TCP_SYN_RETRY_MS));
	}

	if (error != 0) {
		irq = spin_lock_irqsave(&socket->lock);
		tcp_connect_cancel_locked(endpoint, generation, &cancelled);
		spin_unlock_irqrestore(&socket->lock, irq);
		tcp_discard_free(&cancelled);
		return error;
	}

	/* Succeeded: the SYN went. */
	*started = generation;
	return 0;
}

/*
 * Gives the segment size this end's route to a connection's peer carries,
 * which bounds the data a Fast Open SYN takes.
 */
static uint32_t
tcp_fastopen_own_mss(
	struct tcp_endpoint *endpoint)
{
	struct net_device *device;
	struct in6_addr source6;
	uint32_t source;
	uint32_t mss;
	int ipv6;
	int error;

	/* The route the SYN will take, and the size over it; RFC 9293's default without one. */
	ipv6 = inet_socket_speaks_ipv6(&endpoint->tcp.inet);
	mss = ipv6 ? TCP_FASTOPEN_MSS_DEFAULT6 : TCP_FASTOPEN_MSS_DEFAULT;
	device = NULL;
	if (ipv6)
		error = tcp6_route(endpoint, &device, &source6);
	else
		error = tcp_route(endpoint, &device, &source);

	/* The size the path carries. */
	if (error == 0)
		mss = tcp_path_mss(endpoint, device, ipv6);

	/* Gives back the route's device. */
	if (device != NULL)
		net_device_release(device);

	/* Succeeded: the size. */
	return mss;
}

/*
 * Sends with an address: on a socket that set TCP_FASTOPEN and has not
 * connected, an implied connect whose SYN carries the first bytes when a
 * cookie for the server is known (FreeBSD's way; RFC 7413 section 4.2.2).
 * The rest, and all of it without a cookie, go once the handshake is done:
 * a blocking call waits for that, a non-blocking one gives what the SYN
 * took, or EINPROGRESS when it took nothing.  An address on a socket
 * already connected is not looked at, as a connected stream has one peer;
 * one on a socket without Fast Open is refused with EINVAL.
 */
static ssize_t
tcp_fastopen_sendto(
	struct tcp_endpoint *endpoint,
	const void *buffer,
	size_t length,
	int flags,
	const struct sockaddr *address,
	socklen_t address_length)
{
	struct socket *socket;
	unsigned long irq;
	uint32_t generation;
	size_t taken;
	ssize_t result;
	int fastopen;
	int closed;
	int error;

	/* The socket's switch and whether it has begun connecting. */
	socket = &endpoint->tcp.inet.socket;
	irq = spin_lock_irqsave(&socket->lock);

	fastopen = endpoint->tcp.tfo_on != 0;
	closed = endpoint->tcp.state == TCP_CLOSED;

	spin_unlock_irqrestore(&socket->lock, irq);

	/* A connected socket sends as without the address; one without Fast Open does not take one. */
	if (!closed) {
		result = tcp_send_bytes(socket, buffer, NULL, 0, length, flags);
		return result;
	}

	/* A socket without Fast Open has no way to send before it is connected. */
	if (!fastopen)
		return -EINVAL;

	/* The implied connect, with what the SYN may take. */
	error = tcp_connect_start(endpoint, address, address_length, buffer, length, &generation);
	if (error != 0)
		return -(ssize_t)error;

	/* What the SYN took. */
	irq = spin_lock_irqsave(&socket->lock);

	taken = 0;
	if (endpoint->tcp.tfo_syn_data != 0 && endpoint->tcp.send_count != 0)
		taken = endpoint->tcp.send_queue[endpoint->tcp.send_first].length;

	spin_unlock_irqrestore(&socket->lock, irq);

	/* All of it went in the SYN. */
	if (taken == length)
		return (ssize_t)taken;

	/* The rest after the handshake, which tcp_send_bytes waits for while the call may wait. */
	result = tcp_send_bytes(socket, (const uint8_t *)buffer + taken, NULL, 0, length - taken, flags);
	if (result >= 0)
		return (ssize_t)taken + result;

	/* When the rest failed, the SYN's data is what went. */
	if (taken != 0)
		return (ssize_t)taken;

	/* A rest that would wait leaves the connect in progress. */
	if (result == -EAGAIN)
		return -EINPROGRESS;

	/* Nothing went. */
	return result;
}

/* Starts or resumes an active connection to a peer. */
static int
tcp_connect(
	struct socket *socket,
	const struct sockaddr *address,
	socklen_t length,
	unsigned io_flags)
{
	struct tcp_endpoint *endpoint;
	struct thread *thread;
	struct tcp_discard cancelled;
	uint64_t deadline;
	uint64_t timeout;
	uint32_t generation;
	unsigned long irq;
	int error;
	uint64_t sequence;

	/* Starts with the endpoint, the calling thread, an empty discard list and no deadline. */
	endpoint = tcp_endpoint(socket);
	thread = thread_current();
	tcp_discard_init(&cancelled);
	deadline = 0;

	/*
	 * STOP/CONT is transparent at the syscall layer.  A redispatched connect
	 * resumes the existing attempt; an ordinary second connect still
	 * observes EALREADY/EISCONN as required by the socket API.
	 */
	if (thread != NULL && thread->syscall_stop_redispatch) {
		irq = spin_lock_irqsave(&socket->lock);
		if (endpoint->tcp.state == TCP_ESTABLISHED) {
			endpoint->tcp.connect_wait_deadline = 0;
			spin_unlock_irqrestore(&socket->lock, irq);
			return 0;
		}

		/* An error the attempt reported ends the wait with that error. */
		if (socket->error != 0) {
			error = socket->error;
			socket->error = 0;
			endpoint->tcp.connect_wait_deadline = 0;
			spin_unlock_irqrestore(&socket->lock, irq);
			return error;
		}

		/* An attempt that is gone cannot be resumed. */
		if (endpoint->tcp.state != TCP_SYN_SENT ||
		    endpoint->tcp.active_connect_generation == 0) {
			endpoint->tcp.connect_wait_deadline = 0;
			spin_unlock_irqrestore(&socket->lock, irq);
			return ECONNABORTED;
		}

		/* Resumes the wait for the attempt in progress. */
		generation = endpoint->tcp.active_connect_generation;
		deadline = endpoint->tcp.connect_wait_deadline;
		goto wait_for_connect;
	}

	/* Starts the attempt: the peer recorded, the SYN sent (with Fast Open's request when the socket set it). */
	error = tcp_connect_start(endpoint, address, length, NULL, 0, &generation);
	if (error != 0)
		return error;

	/* A non-blocking connect completes through the timer and poll. */
	if ((io_flags & SOCKET_IO_NONBLOCK) != 0)
		return EINPROGRESS;

	/* Without a thread to wait on, the call cannot wait. */
	if (thread == NULL)
		return EAGAIN;

	/* Applies the send timeout as the wait deadline. */
	irq = spin_lock_irqsave(&socket->lock);

	timeout = socket->send_timeout_ticks;
	if (timeout != 0) {
		error = kern_deadline_after(sched_ticks(), timeout, &deadline);
		if (error != 0) {
			tcp_connect_cancel_locked(endpoint, generation, &cancelled);
			spin_unlock_irqrestore(&socket->lock, irq);
			tcp_discard_free(&cancelled);
			return error;
		}
	}

	/* Records the deadline, so a redispatched connect waits for the same one. */
	endpoint->tcp.connect_wait_deadline = deadline;
wait_for_connect:
	/* Waits for the handshake, a failure, or the deadline. */
	while (endpoint->tcp.state == TCP_SYN_SENT &&
	    endpoint->tcp.active_connect_generation == generation &&
	    socket->error == 0) {
		sequence = waitq_sequence(&socket->connect_waitq);
		error = waitq_sleep(&socket->connect_waitq, &socket->lock,
		    sequence, deadline, WAITQ_INTERRUPTIBLE);
		if (error == EINTR) {
			/*
			 * POSIX requires an interrupted blocking connect to leave
			 * the request in progress.  The retransmission timer owns
			 * the SYN_SENT attempt from here; poll(POLLOUT) plus
			 * SO_ERROR observes completion.
			 */
			spin_unlock_irqrestore(&socket->lock, irq);
			return EINTR;
		}

		if (error == ETIMEDOUT) {
			tcp_connect_cancel_locked(endpoint, generation, &cancelled);
			spin_unlock_irqrestore(&socket->lock, irq);
			tcp_discard_free(&cancelled);
			return error;
		}
	}

	/* Reports a recorded failure, or the final state. */
	if (socket->error != 0) {
		error = socket->error;
		socket->error = 0;
		endpoint->tcp.connect_wait_deadline = 0;
		spin_unlock_irqrestore(&socket->lock, irq);
		return error;
	}

	if (endpoint->tcp.state == TCP_ESTABLISHED)
		error = 0;
	else
		error = ETIMEDOUT;
	endpoint->tcp.connect_wait_deadline = 0;

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Sends one segment of data on an established connection. */
static ssize_t
tcp_sendto(
	struct socket *socket,
	const void *buffer,
	size_t length,
	int flags,
	const struct sockaddr *address,
	socklen_t address_length)
{
	ssize_t result;

	/* Rejects a missing buffer. */
	if (buffer == NULL && length != 0)
		return -EINVAL;

	/* An address: Fast Open's implied connect (tcp_fastopen_sendto). */
	if (address != NULL) {
		result = tcp_fastopen_sendto(tcp_endpoint(socket), buffer, length, flags, address, address_length);
		return result;
	}

	/* Sends from the kernel buffer. */
	result = tcp_send_bytes(socket, buffer, NULL, 0, length, flags);

	/* The bytes queued, or why none were. */
	return result;
}

/* Sends from a writer's pinned pages without an address (write(2), socket_file_write_pinned). */
static ssize_t
tcp_send_pinned(
	struct socket *socket,
	const struct uaccess_pin *pin,
	size_t offset,
	size_t length,
	int flags)
{
	ssize_t result;

	/* Rejects a missing pin. */
	if (pin == NULL && length != 0)
		return -EINVAL;

	/* Sends from the pages. */
	result = tcp_send_bytes(socket, NULL, pin, offset, length, flags);

	/* The bytes queued, or why none were. */
	return result;
}

/*
 * Queues bytes for the peer, from a kernel buffer or (pin not NULL) from
 * length bytes at pin_offset in a writer's pinned pages.
 */
static ssize_t
tcp_send_bytes(
	struct socket *socket,
	const void *buffer,
	const struct uaccess_pin *pin,
	size_t pin_offset,
	size_t length,
	int flags)
{
	struct tcp_endpoint *endpoint;
	struct thread *thread;
	unsigned long irq;
	enum tcp_state state;
	size_t total;
	size_t chunk;
	size_t tail;
	uint8_t segment_flags;
	int standard_only;
	int resize;
	int room;
	int grow;
	int grow_tried;
	int early;
	int error;
	uint64_t sequence;

	endpoint = tcp_endpoint(socket);
	thread = thread_current();

	/* Rejects unsupported flags. */
	if ((flags & ~(MSG_DONTWAIT | MSG_NOSIGNAL)) != 0)
		return -EINVAL;

	/*
	 * A shut-down or unconnected socket cannot send; what ended a
	 * connection (a reset: ECONNRESET) is told once, first.
	 */
	irq = spin_lock_irqsave(&socket->lock);

	/*
	 * A Fast Open child that accept(2) gave before its handshake ended,
	 * and a Fast Open client whose SYN went, send once established: a
	 * write waits for that, as one on a connecting socket would, or fails
	 * with EAGAIN when it may not wait.
	 */
	for (;;) {
		early = endpoint->tcp.state == TCP_SYN_RECEIVED && endpoint->tcp.tfo_early != 0;
		if (endpoint->tcp.state == TCP_SYN_SENT && endpoint->tcp.tfo_on != 0)
			early = 1;

		/* Stops waiting once the connection is established or has failed. */
		if (!early || socket->error != 0)
			break;

		/* A call that may not wait fails now. */
		if ((flags & MSG_DONTWAIT) != 0 || thread == NULL) {
			spin_unlock_irqrestore(&socket->lock, irq);
			return -EAGAIN;
		}

		/* Sleeps on the send queue until the handshake lets data go early, or a signal comes. */
		sequence = waitq_sequence(&socket->send_waitq);
		error = waitq_sleep(&socket->send_waitq, &socket->lock, sequence, 0, WAITQ_INTERRUPTIBLE);
		if (error == EINTR) {
			spin_unlock_irqrestore(&socket->lock, irq);
			return -EINTR;
		}
	}

	error = 0;
	if (endpoint->tcp.state != TCP_ESTABLISHED && endpoint->tcp.state != TCP_CLOSE_WAIT) {
		error = socket->error;
		socket->error = 0;
	}
	if (error != 0) {
		spin_unlock_irqrestore(&socket->lock, irq);
		return -error;
	}

	if (socket->write_shutdown) {
		spin_unlock_irqrestore(&socket->lock, irq);
		if ((flags & MSG_NOSIGNAL) == 0 && thread != NULL &&
		    thread->proc != NULL)
			(void)signal_send_thread(thread, SIGPIPE);
		return -EPIPE;
	}

	/*
	 * A connection sends while it is established, and after the peer's FIN
	 * too (CLOSE_WAIT): the peer shut only its own writing and still reads
	 * the answer (RFC 793: a client's request, SHUT_WR, then the
	 * answer).
	 */
	if (endpoint->tcp.state != TCP_ESTABLISHED &&
	    endpoint->tcp.state != TCP_CLOSE_WAIT) {
		spin_unlock_irqrestore(&socket->lock, irq);
		return -ENOTCONN;
	}

	spin_unlock_irqrestore(&socket->lock, irq);

	if (length == 0)
		return 0;

	/*
	 * Queues the bytes a segment at a time, each of the connection's
	 * segment size, for as long as the ring and the windows have room;
	 * the call returns what it queued, waiting for room only before its
	 * first segment.  A segment the device or the pool refuses on its way
	 * out stays queued for the output retry, so the writer
	 * goes on without sleeping for it.  Only two things send it back to
	 * wait: another writer took the room first, and it waits for room
	 * again; or no packet was left for the segment's copy, and it sleeps
	 * TCP_SEND_RETRY_MS, since the pool the whole stack shares tells no
	 * one when it has packets again.  A blocking send waits as long as the
	 * connection lasts; only a signal, an error or the end of the
	 * connection ends the wait.
	 */
	total = 0;
	error = 0;
	standard_only = 0;
	while (total < length) {
		/*
		 * The next segment: the connection's size, or what is left; one
		 * a standard packet holds once the pool had no jumbo packet for
		 * a copy (smaller than the segment size is always allowed); or
		 * what the short last segment still takes, which fills it.  Its
		 * size and the room for it are found in one hold of the lock.
		 */
		irq = spin_lock_irqsave(&socket->lock);

		chunk = tcp_segment_size_locked(endpoint);
		tail = tcp_tail_room_locked(endpoint);
		if (tail != 0)
			chunk = tail;

		/* Keeps the piece within what a standard packet carries after a jumbo copy failed, and within the write. */
		if (standard_only && chunk > TCP_SEGMENT_MAX)
			chunk = TCP_SEGMENT_MAX;
		if (chunk > length - total)
			chunk = length - total;

		/*
		 * Waits for room rather than for silence: several segments may
		 * be queued, so the send proceeds as long as the ring has a
		 * free entry and the windows have space for this many more
		 * bytes.  A full ring the buffer asks to be larger grows first,
		 * once for each look at the room.  Past the first segment the
		 * call returns instead.
		 */
		grow_tried = 0;
		for (;;) {
			room = endpoint->tcp.send_count < endpoint->tcp.send_capacity &&
			    tcp_send_room_locked(endpoint, chunk) &&
			    tcp_send_buffer_room_locked(endpoint, chunk) &&
			    (chunk <= TCP_SEGMENT_MAX ||
			    endpoint->tcp.send_jumbo < TCP_SEND_JUMBO_MAX);
			if (room)
				break;

			/* A ring that alone holds the segment back grows, and the room is looked at again. */
			grow = !grow_tried && tcp_send_ring_wants_locked(endpoint, chunk);
			if (grow) {
				spin_unlock_irqrestore(&socket->lock, irq);
				grow_tried = 1;
				(void)tcp_send_ring_grow(endpoint);
				irq = spin_lock_irqsave(&socket->lock);
				continue;
			}

			/* What was queued already is the call's result. */
			if (total != 0) {
				spin_unlock_irqrestore(&socket->lock, irq);
				return (ssize_t)total;
			}

			if ((flags & MSG_DONTWAIT) != 0 || thread == NULL) {
				spin_unlock_irqrestore(&socket->lock, irq);
				return -EAGAIN;
			}

			sequence = waitq_sequence(&socket->send_waitq);
			error = waitq_sleep(&socket->send_waitq, &socket->lock, sequence,
			    0, WAITQ_INTERRUPTIBLE);
			if (socket->error != 0) {
				error = socket->error;
				socket->error = 0;
				spin_unlock_irqrestore(&socket->lock, irq);
				return -error;
			}

			/* A signal ends the wait. */
			if (error == EINTR) {
				spin_unlock_irqrestore(&socket->lock, irq);
				return -EINTR;
			}

			/* Woken: a ring still full may grow again. */
			grow_tried = 0;
		}

		/* Our own traffic also restarts the idle period. */
		if (endpoint->tcp.state == TCP_ESTABLISHED && socket->keepalive != 0) {
			endpoint->tcp.keepalive_probes = 0;
			endpoint->tcp.keepalive_deadline =
			    sched_ticks() + endpoint->tcp.keepalive_idle;
		}

		spin_unlock_irqrestore(&socket->lock, irq);

		/* Queues the segment and sends it, or leaves it to the output retry; the write's last one is pushed. */
		segment_flags = TCP_ACK;
		if (total + chunk == length)
			segment_flags |= TCP_PSH;
		if (pin != NULL) {
			error = tcp_send_reliable(endpoint, segment_flags, NULL, pin, pin_offset + total, chunk);
		} else {
			error = tcp_send_reliable(endpoint, segment_flags, (const uint8_t *)buffer + total, NULL, 0,
			    chunk);
		}

		/* Queued: the next segment. */
		if (error == 0) {
			total += chunk;
			continue;
		}

		/* No jumbo packet for the copy: the segment is cut to fit a standard one, at once. */
		if (error == ENOBUFS && chunk > TCP_SEGMENT_MAX) {
			standard_only = 1;
			continue;
		}

		/*
		 * A segment the path's MTU, lowered meanwhile (a Packet Too
		 * Big), no longer carries was taken back: its bytes go again at
		 * the new size.
		 */
		if (error == EMSGSIZE) {
			irq = spin_lock_irqsave(&socket->lock);

			resize = chunk > tcp_segment_size_locked(endpoint);

			spin_unlock_irqrestore(&socket->lock, irq);

			/* The bytes go again at the new size. */
			if (resize)
				continue;
		}

		/* What was queued already is the call's result; the error, if it lasts, is the next call's. */
		if (total != 0)
			return (ssize_t)total;

		/* Another writer took the room first: waits for room again. */
		if (error == EAGAIN)
			continue;

		/* An error the connection cannot pass. */
		if (error != ENOBUFS)
			return -error;

		/* No packet for the copy: a writer that does not wait is told to try later. */
		if ((flags & MSG_DONTWAIT) != 0 || thread == NULL)
			return -EAGAIN;
		if (signal_pending_unblocked(thread))
			return -EINTR;
		irq = spin_lock_irqsave(&socket->lock);

		error = socket->error;
		socket->error = 0;
		state = endpoint->tcp.state;

		/* The sleep below is counted for net.tcpstats when it is taken. */
		if (error == 0 && (state == TCP_ESTABLISHED || state == TCP_CLOSE_WAIT))
			endpoint->tcp.counters.send_buffer_sleeps++;

		spin_unlock_irqrestore(&socket->lock, irq);

		/* A failed or ended connection stops the wait; otherwise the pool gets a moment. */
		if (error != 0)
			return -error;
		if (state != TCP_ESTABLISHED && state != TCP_CLOSE_WAIT)
			return -EPIPE;
		sched_sleep(sched_ticks() + kern_ms_to_ticks(TCP_SEND_RETRY_MS));
	}

	/* Succeeded: the bytes are queued, and the connection delivers them. */
	return (ssize_t)total;
}

/* Receives data from the socket's queue, keeping an unread remainder. */
static ssize_t
tcp_recvfrom(
	struct socket *socket,
	void *buffer,
	size_t length,
	int flags,
	struct sockaddr *address,
	socklen_t *address_length)
{
	struct tcp_endpoint *endpoint;
	struct packet_buf *packet;
	size_t copied;
	size_t take;
	int dequeue_flags;
	int error;

	endpoint = tcp_endpoint(socket);

	(void)address;
	(void)address_length;

	/* A shut-down or drained closing connection reports end of file. */
	if (tcp_receive_at_end(endpoint))
		return 0;

	/*
	 * Takes the queued packets in order and copies what fits, waiting (as
	 * the flags allow) only for the first: one read takes as much as is
	 * queued, up to its length.  A short unread suffix goes back to the
	 * queue's head.  The end-of-file marker, an empty packet, ends the
	 * read: taken alone it is the end of the stream, after data it goes
	 * back for the next read.
	 */
	copied = 0;
	dequeue_flags = flags & MSG_DONTWAIT;
	for (;;) {
		/* The next packet; past the first, only one already queued. */
		error = socket_dequeue_packet(socket, dequeue_flags, &packet);
		if (error != 0) {
			if (copied != 0)
				break;
			return -error;
		}

		/* Past the first packet, only one already queued is taken. */
		dequeue_flags = MSG_DONTWAIT;

		/* The end of the stream after data waits for the next read. */
		if (packet->length == 0 && copied != 0) {
			(void)socket_requeue_packet_front(socket, packet);
			break;
		}

		/* The part of it that fits. */
		take = packet->length;
		if (take > length - copied)
			take = length - copied;
		if (take != 0)
			kern_memcpy((uint8_t *)buffer + copied, packet->data, take);
		copied += take;

		if ((flags & MSG_PEEK) != 0) {
			(void)socket_requeue_packet_front(socket, packet);
			break;
		}

		/* A short unread suffix goes back to the head; the read is full. */
		if (take < packet->length) {
			(void)packet_buf_pull(packet, take);
			(void)socket_requeue_packet_front(socket, packet);
			break;
		}
		packet_buf_free(packet);

		/* The end of the stream taken alone, or a full read, ends it. */
		if (take == 0 || copied == length)
			break;
	}

	if ((flags & MSG_PEEK) != 0)
		return (ssize_t)copied;

	/* Tells the peer when the read opened enough receive window. */
	tcp_receive_room_told(endpoint);

	/* Reports the bytes received. */
	return (ssize_t)copied;
}

/* Receives directly into a user buffer, pinning only the bytes being copied. */
static ssize_t
tcp_recv_user(
	struct socket *socket,
	uintptr_t address,
	size_t length,
	int flags)
{
	struct tcp_endpoint *endpoint;
	struct uaccess_pin pin;
	struct packet_buf *list;
	struct packet_buf *packet;
	struct packet_buf *next;
	size_t copied;
	size_t queued;
	size_t count;
	size_t pin_offset;
	size_t take;
	int wait_flags;
	int partial;
	int error;

	endpoint = tcp_endpoint(socket);

	/* Rejects unsupported receive flags. */
	if ((flags & ~MSG_DONTWAIT) != 0)
		return -EINVAL;

	/* A zero-length receive transfers nothing. */
	if (length == 0)
		return 0;

	/* A shut-down or drained closing connection reports end of file. */
	if (tcp_receive_at_end(endpoint))
		return 0;

	/*
	 * Waits until data is queued, pins only the user pages needed for what
	 * is queued up to the remaining request, then takes and copies out the
	 * packets in one batch without holding socket->lock during pin or copy.
	 */
	copied = 0;
	while (copied < length) {
		if (copied != 0)
			wait_flags = MSG_DONTWAIT;
		else
			wait_flags = flags & MSG_DONTWAIT;

		/* Waits for data or an end-of-stream marker to reach the queue. */
		error = socket_wait_stream(socket, wait_flags, &queued);
		if (error != 0) {
			if (copied != 0)
				break;
			return -error;
		}

		/* Handles an empty end-of-stream marker at the queue head. */
		if (queued == 0) {
			if (copied != 0)
				break;

			list = socket_take_stream(socket, 0, &partial);
			if (list == NULL)
				continue;
			if (list->length == 0) {
				packet_buf_free(list);
				return 0;
			}
			socket_return_stream(socket, list);
			continue;
		}

		/* Pins only the bytes currently queued, capped by the remaining request. */
		count = length - copied;
		if (queued < count)
			count = queued;
		error = uaccess_pin(address + copied, count, HAL_SPACE_WRITE, &pin);
		if (error != 0) {
			if (copied != 0)
				break;
			return -error;
		}

		/* Takes up to count bytes; retries the wait if another reader drained first. */
		list = socket_take_stream(socket, count, &partial);
		(void)partial;
		if (list == NULL) {
			uaccess_unpin(&pin);
			continue;
		}

		/* Copies each packet directly into the pinned user pages. */
		pin_offset = 0;
		for (packet = list; packet != NULL; packet = next) {
			next = packet->next;

			/* An end-of-stream marker stops a concurrent read cleanly. */
			if (packet->length == 0) {
				if (copied == 0) {
					packet->next = NULL;
					packet_buf_free(packet);
					if (next != NULL)
						socket_return_stream(socket, next);
					uaccess_unpin(&pin);
					return 0;
				}
				socket_return_stream(socket, packet);
				uaccess_unpin(&pin);
				goto done;
			}

			/* Copies what fits in this pinned range, returning any unread suffix. */
			take = packet->length;
			if (take > count - pin_offset)
				take = count - pin_offset;
			if (take == 0) {
				socket_return_stream(socket, packet);
				break;
			}

			error = copyout_pinned(&pin, pin_offset, packet->data, take);
			if (error != 0) {
				socket_return_stream(socket, packet);
				uaccess_unpin(&pin);
				if (copied != 0)
					goto done;
				return -error;
			}

			pin_offset += take;
			copied += take;
			if (take < packet->length) {
				(void)packet_buf_pull(packet, take);
				socket_return_stream(socket, packet);
				break;
			}

			packet->next = NULL;
			packet_buf_free(packet);
		}

		uaccess_unpin(&pin);
	}

done:
	if (copied == 0)
		return 0;

	/* Tells the peer when the read opened enough receive window. */
	tcp_receive_room_told(endpoint);

	/* Reports the bytes received. */
	return (ssize_t)copied;
}

/* Reports whether a TCP endpoint has already reached end of stream. */
static int
tcp_receive_at_end(
	const struct tcp_endpoint *endpoint)
{
	const struct socket *socket;

	socket = &endpoint->tcp.inet.socket;

	/* A shut-down or drained closing connection reports end of file. */
	if (socket->read_shutdown)
		return 1;
	if (endpoint->tcp.state == TCP_CLOSE_WAIT && socket->receive_head == NULL)
		return 1;

	/*
	 * After the peer's FIN was read once (its end-of-file marker taken),
	 * every later read reports the end again instead of waiting for data
	 * that cannot come (a client that shut its own side first
	 * reaches TIME_WAIT, and its second read slept for ever).
	 */
	if ((endpoint->tcp.state == TCP_LAST_ACK ||
	     endpoint->tcp.state == TCP_CLOSING ||
	     endpoint->tcp.state == TCP_TIME_WAIT) &&
	    socket->receive_head == NULL)
		return 1;
	if (endpoint->tcp.state == TCP_CLOSED &&
	    (endpoint->tcp.inet.inet_flags & INET_SOCKET_CONNECTED) != 0 &&
	    socket->error == 0 &&
	    socket->receive_head == NULL)
		return 1;

	/* Otherwise data may still arrive or a pending error remains. */
	return 0;
}

/* Sends a window update when a receive opened a nearly closed window. */
static void
tcp_receive_room_told(
	struct tcp_endpoint *endpoint)
{
	struct socket *socket;
	uint32_t window;
	uint32_t mss;
	uint32_t offered;
	uint32_t opened;
	uint32_t step;
	unsigned long irq;
	int update;
	int sent;

	socket = &endpoint->tcp.inet.socket;

	/*
	 * Tells the peer about room the read has made (RFC 1122 4.2.3.3) when
	 * the window it was told of was nearly closed: too small for a full
	 * segment and now able to take one, or under two segments and now two
	 * segments larger.  A sender whose segments are larger than ours
	 * (QEMU's user network sends 1440 bytes whatever MSS we offer) avoids
	 * sending into a small window and would otherwise wait seconds for its
	 * persist timer each time the queue fills.  A window that was not
	 * nearly closed is left to the next acknowledgement.  This stack's own
	 * sender sends a segment it put beyond a closed or too small window
	 * again when an acknowledgement shows the window takes it;
	 * a segment refused for want of room although the window took it is
	 * resent on duplicate acknowledgements or the timer (that keeps the
	 * window's promise).
	 */
	window = tcp_receive_window(endpoint);
	mss = tcp_receive_segment(endpoint);
	offered = tcp_receive_offered(endpoint);
	update = 0;
	if (window > offered) {
		opened = window - offered;
		step = tcp_receive_sws_step(endpoint);
		if (offered < mss && opened >= step)
			update = 1;
		else if (opened >= 2U * mss || opened >= socket->receive_hiwat_bytes / 2U)
			update = 1;
	}

	if (update != 0 &&
	    (endpoint->tcp.state == TCP_ESTABLISHED ||
	     endpoint->tcp.state == TCP_FIN_WAIT_1 ||
	     endpoint->tcp.state == TCP_FIN_WAIT_2)) {
		sent = tcp_send_ack_news(endpoint, 0, 1);

		/*
		 * An update that went is counted for net.tcpstats (a refused one is
		 * sent again later; one an acknowledgement sent meanwhile made
		 * the same as the last did not go).
		 */
		if (sent == 0) {
			irq = spin_lock_irqsave(&socket->lock);

			endpoint->tcp.counters.window_updates_out++;

			spin_unlock_irqrestore(&socket->lock, irq);
		}
	}
}

/*
 * Reports what the peer was last offered and has not filled: the right
 * edge of the last window sent less receive_next (0 once it is passed, or
 * before any window went).  Read without the socket lock, as the window.
 */
static uint32_t
tcp_receive_offered(
	const struct tcp_endpoint *endpoint)
{
	int filled;

	/* None went yet. */
	if (endpoint->tcp.receive_edge_set == 0)
		return 0;

	/* Or it is filled. */
	filled = tcp_sequence_at_or_before(endpoint->tcp.receive_edge, endpoint->tcp.receive_next);
	if (filled)
		return 0;

	/* Succeeded: the part left. */
	return endpoint->tcp.receive_edge - endpoint->tcp.receive_next;
}

/*
 * Reports the least step the offered window's right edge moves by (RFC
 * 9293 section 3.8.6.2.2): half the receive buffer or a segment of the
 * size the peer sends, the smaller.
 */
static uint32_t
tcp_receive_sws_step(
	const struct tcp_endpoint *endpoint)
{
	uint32_t half;
	uint32_t mss;

	/* The smaller of the two. */
	half = (uint32_t)(endpoint->tcp.inet.socket.receive_hiwat_bytes / 2U);
	mss = tcp_receive_segment(endpoint);
	if (half < mss)
		return half;

	/* Succeeded: a segment. */
	return mss;
}

/*
 * Reports the window to advertise: the room left in the receive queue.
 *
 * The queue is bounded twice, by bytes and by how many packets it may hold
 * (the packets come from one small pool the whole stack shares), so the
 * window is the smaller of the bytes left and SOCKET_STREAM_PACKET_BYTES for
 * each packet left, which every packet but the last holds at least.  A connection that offered segments larger than a standard packet
 * holds also promises no more than TCP_RECEIVE_JUMBO_MAX jumbo packets,
 * those its queue holds counted, for the pool has few of them.  A peer
 * that keeps within it is never refused.  It is read without
 * the socket lock, because segments are also sent with that lock held; a
 * value a moment old is what any peer sees anyway.  It is in bytes; the
 * segment's field scales it.
 */
static uint32_t
tcp_receive_window(
	struct tcp_endpoint *endpoint)
{
	const struct socket *socket = &endpoint->tcp.inet.socket;
	size_t limit = socket->receive_hiwat_bytes;
	size_t used = socket->receive_bytes;
	size_t room;
	size_t packets;
	size_t jumbo;
	uint32_t mss;

	/* The bytes left. */
	room = used < limit ? limit - used : 0;

	/* A full segment for each packet the queue may still take. */
	if (socket->receive_packet_limit != 0) {
		packets = socket->receive_packets < socket->receive_packet_limit ?
		    socket->receive_packet_limit - socket->receive_packets : 0;
		if (room > packets * SOCKET_STREAM_PACKET_BYTES)
			room = packets * SOCKET_STREAM_PACKET_BYTES;
	}

	/* A jumbo segment for each jumbo packet the connection may still hold. */
	mss = endpoint->tcp.receive_mss;
	if (mss > TCP_SEGMENT_MAX) {
		jumbo = socket->receive_jumbo < TCP_RECEIVE_JUMBO_MAX ?
		    TCP_RECEIVE_JUMBO_MAX - socket->receive_jumbo : 0;
		if (room > jumbo * mss)
			room = jumbo * mss;
	}

	/* No more than the largest scaled field says (the caller scales and rounds it). */
	if (room > (size_t)0xffffU << TCP_WSCALE_MAX)
		room = (size_t)0xffffU << TCP_WSCALE_MAX;
	return (uint32_t)room;
}

/*
 * Takes up to wanted packets from the receive queues' shared budget, as
 * many as it has left, and reports how many it took.
 */
static unsigned
tcp_receive_extra_take(
	unsigned wanted)
{
	struct packet_buf_pool_usage usage;
	unsigned budget;
	unsigned taken;
	unsigned granted;
	int exchanged;

	/* The budget is a share of the packets the pool really got (fewer when memory was short). */
	packet_buf_pool_usage(&usage);
	budget = usage.total / TCP_RECEIVE_EXTRA_SHARE;

	/* Adds the part granted to what the queues hold, unless another socket moved it meanwhile. */
	taken = atomic_load_acquire(&tcp_receive_extra_packets);
	for (;;) {
		/* Nothing is left to take. */
		if (taken >= budget)
			return 0;

		granted = budget - taken;
		if (granted > wanted)
			granted = wanted;
		exchanged = atomic_compare_exchange(&tcp_receive_extra_packets, &taken, taken + granted);
		if (exchanged)
			break;
	}

	/* Succeeded: the packets this socket now holds of the budget. */
	return granted;
}

/* Gives packets a receive queue held back to the shared budget. */
static void
tcp_receive_extra_give(
	unsigned count)
{
	/* Nothing held is nothing to give. */
	if (count == 0)
		return;

	/* Subtracts them (adding the two's complement). */
	(void)atomic_fetch_add_relaxed(&tcp_receive_extra_packets, 0U - count);
}

/*
 * Sets how many packets a connection's receive queue may hold: packets,
 * but never fewer than TCP_RECEIVE_PACKETS, and those beyond it only as
 * the shared budget grants them (packets beyond what it had are taken,
 * those it no longer needs given back).  Reports the limit set.  The
 * caller holds the socket lock, or the socket is not yet reachable.
 */
static unsigned
tcp_receive_packets_set_locked(
	struct tcp_endpoint *endpoint,
	unsigned packets)
{
	unsigned wanted;
	unsigned held;

	/* The packets wanted beyond the default. */
	wanted = 0;
	if (packets > TCP_RECEIVE_PACKETS)
		wanted = packets - TCP_RECEIVE_PACKETS;

	/* Takes what is missing from the budget, or gives back what is not needed. */
	held = endpoint->tcp.receive_extra_packets;
	if (wanted > held) {
		held += tcp_receive_extra_take(wanted - held);
	} else if (wanted < held) {
		tcp_receive_extra_give(held - wanted);
		held = wanted;
	}

	/* The queue's limit counts what it holds of the budget. */
	endpoint->tcp.receive_extra_packets = held;
	endpoint->tcp.inet.socket.receive_packet_limit = TCP_RECEIVE_PACKETS + held;

	/* Succeeded: the limit now in force. */
	return TCP_RECEIVE_PACKETS + held;
}

/*
 * Reads the time in microseconds from the machine's monotonic counter, for
 * the receive buffer's sizing: the clock's tick (a millisecond or ten) is
 * longer than a round trip on a LAN.  Reports 0 without a counter.
 */
static int
tcp_receive_clock_us(
	uint64_t *now_us)
{
	uint64_t counter;
	uint64_t frequency;
	bool have;

	/* Refuses when the machine has no counter, or one of no known rate. */
	have = kern_rtc_read_counter(&counter, &frequency);
	if (!have || frequency == 0)
		return 0;

	/* Whole seconds and the rest apart, so that the product stays within 64 bits. */
	*now_us = counter / frequency * 1000000U + counter % frequency * 1000000U / frequency;

	/* Succeeded: the time is read. */
	return 1;
}

/*
 * Starts a measurement for the receive buffer's sizing at now_us: it ends
 * when receive_next passes the right edge of the window this end offers
 * now (at least a segment ahead).  The caller holds the socket lock.
 */
static void
tcp_receive_tune_start_locked(
	struct tcp_endpoint *endpoint,
	uint64_t now_us)
{
	uint32_t window;
	uint32_t mss;

	/* The window as the next acknowledgement offers it, a segment at least. */
	window = tcp_receive_window(endpoint);
	mss = tcp_receive_mss(endpoint);
	if (window < mss)
		window = mss;

	/* The measurement runs from here to that edge. */
	endpoint->tcp.receive_tune_base = endpoint->tcp.receive_next;
	endpoint->tcp.receive_tune_mark = endpoint->tcp.receive_next + window;
	endpoint->tcp.receive_tune_start_us = now_us;
	endpoint->tcp.receive_tune_on = 1;
}

/*
 * Grows a connection's receive buffer when its window is what holds the
 * transfer back (dynamic right-sizing), after a payload queued in order.
 *
 * A measurement ends when the window it began with has arrived: as long as
 * the window holds the peer back, that takes one round trip, and longer
 * otherwise.  The round trip as this end sees it, receive_rtt_us, is the
 * shortest of those times.  What one round trip brings is then the bytes
 * received scaled by the round trip over the time they took (a window that
 * took longer than a round trip did not hold the peer back, and its bytes
 * count for less); when TCP_RECEIVE_AUTO_GROWTH_EIGHTHS of that is more
 * than the buffer, and the reader keeps up (the queue holds less than half
 * the buffer, so the window is what limits, not the reader), the buffer
 * grows to it, up to TCP_RECEIVE_AUTO_MAX and as far as the shared budget
 * lets the packet limit follow.  It never shrinks: a window offered stays
 * offered.
 * The caller holds the socket lock.
 */
static void
tcp_receive_tune_locked(
	struct tcp_endpoint *endpoint)
{
	struct socket *socket = &endpoint->tcp.inet.socket;
	uint64_t now_us;
	uint64_t elapsed;
	uint64_t received;
	uint64_t round_trip;
	uint64_t wanted;
	unsigned packets;
	int passed;
	int have;

	/* Only a buffer that grows by itself is measured. */
	if (endpoint->tcp.receive_auto == 0)
		return;

	/* A measurement whose window has not all arrived goes on. */
	if (endpoint->tcp.receive_tune_on) {
		passed = tcp_sequence_at_or_before(endpoint->tcp.receive_tune_mark, endpoint->tcp.receive_next);
		if (!passed)
			return;
	}

	/* The time now; without a counter nothing is measured. */
	have = tcp_receive_clock_us(&now_us);
	if (!have)
		return;

	/* The first payload starts the first measurement. */
	if (endpoint->tcp.receive_tune_on == 0) {
		tcp_receive_tune_start_locked(endpoint, now_us);
		return;
	}

	/*
	 * A window that came within the counter's resolution says nothing of
	 * the round trip: the measurement goes on to the next window's edge.
	 */
	elapsed = now_us - endpoint->tcp.receive_tune_start_us;
	if (elapsed == 0) {
		endpoint->tcp.receive_tune_mark = endpoint->tcp.receive_next + tcp_receive_window(endpoint);
		return;
	}

	/*
	 * The round trip: the shortest sample yet.  Each is the round trip or
	 * longer, and the round trip itself only while the window holds the
	 * peer back, so a longer one says nothing of it.
	 */
	round_trip = endpoint->tcp.receive_rtt_us;
	if (elapsed > TCP_RTT_SAMPLE_MAX_US)
		elapsed = TCP_RTT_SAMPLE_MAX_US;
	if (round_trip == 0 || elapsed < round_trip)
		round_trip = elapsed;
	endpoint->tcp.receive_rtt_us = (uint32_t)round_trip;

	/* What one round trip brought, and the buffer's share beyond it. */
	received = endpoint->tcp.receive_next - endpoint->tcp.receive_tune_base;
	wanted = received * round_trip / elapsed * TCP_RECEIVE_AUTO_GROWTH_EIGHTHS / 8U;
	if (wanted > TCP_RECEIVE_AUTO_MAX)
		wanted = TCP_RECEIVE_AUTO_MAX;

	/*
	 * The buffer grows when the window held the transfer back: more than
	 * the buffer wanted, and a reader that keeps up.  The bytes follow the
	 * packets the budget granted, which every packet holds at least.
	 */
	if (wanted > socket->receive_hiwat_bytes &&
	    socket->receive_bytes < socket->receive_hiwat_bytes / 2U) {
		packets = (unsigned)((wanted + SOCKET_STREAM_PACKET_BYTES - 1U) / SOCKET_STREAM_PACKET_BYTES);
		packets = tcp_receive_packets_set_locked(endpoint, packets);
		if ((size_t)packets * SOCKET_STREAM_PACKET_BYTES > socket->receive_hiwat_bytes)
			socket->receive_hiwat_bytes = (size_t)packets * SOCKET_STREAM_PACKET_BYTES;
	}

	/* The next measurement starts here. */
	tcp_receive_tune_start_locked(endpoint, now_us);
}

/*
 * Takes a buffer SO_SNDBUF or SO_RCVBUF set (the socket layer has stored
 * its bytes): the buffer no longer grows by itself.  For the receive
 * buffer, the queue's packet limit follows the bytes as far as the shared
 * budget lets it (no fewer than the default), so that a buffer larger than
 * the default is a larger window too.
 */
static void
tcp_buffer_changed(
	struct socket *socket,
	int option)
{
	struct tcp_endpoint *endpoint;
	unsigned long irq;
	unsigned packets;

	/* A send buffer SO_SNDBUF set stays as set: its automatic sizing ends. */
	endpoint = tcp_endpoint(socket);
	if (option == SO_SNDBUF) {
		irq = spin_lock_irqsave(&socket->lock);
		endpoint->tcp.send_auto = 0;
		spin_unlock_irqrestore(&socket->lock, irq);
		return;
	}

	/* Otherwise only the receive buffer concerns the window. */
	if (option != SO_RCVBUF)
		return;

	/* Fixes the buffer and sets the packets it takes. */
	irq = spin_lock_irqsave(&socket->lock);

	endpoint->tcp.receive_auto = 0;
	endpoint->tcp.receive_tune_on = 0;
	if (TCP_RECEIVE_AUTO != 0U) {
		packets = (unsigned)((socket->receive_hiwat_bytes + SOCKET_STREAM_PACKET_BYTES - 1U) /
		    SOCKET_STREAM_PACKET_BYTES);
		(void)tcp_receive_packets_set_locked(endpoint, packets);
	}

	spin_unlock_irqrestore(&socket->lock, irq);
}

/* Shuts down one or both directions, sending a FIN for the write side. */
static int
tcp_shutdown(
	struct socket *socket,
	int how)
{
	struct tcp_endpoint *endpoint;
	enum tcp_state old_state;
	enum tcp_state closing_state;
	unsigned long irq;
	int error;

	endpoint = tcp_endpoint(socket);

	/* Rejects an unknown direction. */
	if (how != SHUT_WR && how != SHUT_RDWR && how != SHUT_RD)
		return EINVAL;

	/* The read side is shut down by flag alone. */
	irq = spin_lock_irqsave(&socket->lock);

	if (how == SHUT_RD || how == SHUT_RDWR)
		socket->read_shutdown = 1;
	if (how == SHUT_RD) {
		spin_unlock_irqrestore(&socket->lock, irq);
		return 0;
	}

	if (socket->write_shutdown) {
		spin_unlock_irqrestore(&socket->lock, irq);
		return 0;
	}

	spin_unlock_irqrestore(&socket->lock, irq);

	/*
	 * A full retransmission ring is first given time to make room for the
	 * FIN, as a close does: a writer that has just filled the ring and
	 * shuts its side is not told to try again.
	 */
	tcp_close_drain(endpoint, TCP_DRAIN_ROOM);
	irq = spin_lock_irqsave(&socket->lock);

	if (socket->write_shutdown) {
		spin_unlock_irqrestore(&socket->lock, irq);
		return 0;
	}

	/* The write side moves to the closing state and sends a FIN. */
	if (endpoint->tcp.state != TCP_ESTABLISHED &&
	    endpoint->tcp.state != TCP_CLOSE_WAIT) {
		spin_unlock_irqrestore(&socket->lock, irq);
		return ENOTCONN;
	}

	old_state = endpoint->tcp.state;
	if (old_state == TCP_CLOSE_WAIT)
		closing_state = TCP_LAST_ACK;
	else
		closing_state = TCP_FIN_WAIT_1;
	socket->write_shutdown = 1;
	endpoint->tcp.state = closing_state;

	spin_unlock_irqrestore(&socket->lock, irq);

	/* A FIN that could not be sent restores the state. */
	error = tcp_send_reliable(endpoint, TCP_FIN | TCP_ACK, NULL, NULL, 0, 0);
	if (error != 0) {
		irq = spin_lock_irqsave(&socket->lock);
		if (endpoint->tcp.state == closing_state) {
			endpoint->tcp.state = old_state;
			socket->write_shutdown = 0;
		}

		spin_unlock_irqrestore(&socket->lock, irq);
	}

	/* Reports why the shutdown failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports the local address. */
static int
tcp_getsockname(
	struct socket *socket,
	struct sockaddr *address,
	socklen_t *length)
{
	struct tcp_endpoint *endpoint;
	int error;

	endpoint = tcp_endpoint(socket);

	/* Reports the failure. */
	error = inet_socket_getsockname(&endpoint->tcp.inet, address, length);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports the peer address. */
static int
tcp_getpeername(
	struct socket *socket,
	struct sockaddr *address,
	socklen_t *length)
{
	struct tcp_endpoint *endpoint;
	unsigned long irq;
	int connecting;
	int error;

	endpoint = tcp_endpoint(socket);

	/*
	 * A connection still being made has no peer yet: a program asks this
	 * after a non-blocking connect to learn whether it is connected.
	 */
	irq = spin_lock_irqsave(&socket->lock);

	connecting = endpoint->tcp.state == TCP_SYN_SENT;

	spin_unlock_irqrestore(&socket->lock, irq);

	if (connecting)
		return ENOTCONN;

	/* Reports the failure. */
	error = inet_socket_getpeername(&endpoint->tcp.inet, address, length);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Closes a socket, aborting its queued children and unregistering it. */
static void
tcp_close(
	struct socket *socket)
{
	struct tcp_endpoint *endpoint;
	struct tcp_endpoint **link;
	struct tcp_socket *queued;
	unsigned long irq;

	/* A connection sends its FIN; a child leaves its listener, and the pending Fast Open connections. */
	endpoint = tcp_endpoint(socket);
	irq = spin_lock_irqsave(&socket->lock);

	tcp_fastopen_pending_give_locked(endpoint);

	spin_unlock_irqrestore(&socket->lock, irq);
	if (endpoint->tcp.state == TCP_ESTABLISHED ||
	    endpoint->tcp.state == TCP_CLOSE_WAIT)
		(void)tcp_shutdown(socket, SHUT_RDWR);
	if (endpoint->tcp.listener != NULL)
		tcp_listener_remove(endpoint);

	/*
	 * A listener aborts every half-open and unaccepted child, each with a
	 * reset to its peer, which no one here will ever serve (as BSD's
	 * soabort and Linux's inet_csk_listen_stop do).
	 */
	queued = endpoint->tcp.half_open_head;
	while (queued != NULL) {
		endpoint->tcp.half_open_head = queued->queue_next;
		queued->queue_next = NULL;
		queued->listener = NULL;
		tcp_abort_connection((struct tcp_endpoint *)queued);
		socket_set_error(&queued->inet.socket, ECONNABORTED);
		socket_release(&queued->inet.socket);
		queued = endpoint->tcp.half_open_head;
	}

	queued = endpoint->tcp.accept_head;
	while (queued != NULL) {
		endpoint->tcp.accept_head = queued->queue_next;
		queued->queue_next = NULL;
		queued->listener = NULL;
		tcp_abort_connection((struct tcp_endpoint *)queued);
		socket_set_error(&queued->inet.socket, ECONNABORTED);
		socket_release(&queued->inet.socket);
		queued = endpoint->tcp.accept_head;
	}

	/* Unregisters the endpoint and frees it. */
	irq = spin_lock_irqsave(&tcp_registry_lock);

	for (link = &tcp_sockets; *link != NULL; link = &(*link)->next) {
		if (*link == endpoint) {
			*link = endpoint->next;
			break;
		}
	}
	if (tcp_lookup_last == endpoint)
		tcp_lookup_last = NULL;

	spin_unlock_irqrestore(&tcp_registry_lock, irq);

	/* The packets its receive queue took beyond the default go back to the other connections. */
	tcp_receive_extra_give(endpoint->tcp.receive_extra_packets);
	endpoint->tcp.receive_extra_packets = 0;

	/* Its slot of the TIME_WAIT limit goes back for another connection. */
	if (endpoint->time_wait_slot != 0) {
		endpoint->time_wait_slot = 0;
		tcp_time_wait_slot_give();
	}

	tcp_retransmit_clear(endpoint);
	tcp_reorder_free(endpoint);
	kern_free(endpoint->tcp.send_queue);
	endpoint->tcp.send_queue = NULL;

	/* The endpoint itself, once no device holds a segment of it. */
	tcp_tsq_free(endpoint);
}

/* Reports whether the wait a closing connection is making is over. */
static int
tcp_drain_done(
	const struct tcp_endpoint *endpoint,
	enum tcp_drain until)
{
	unsigned index;
	unsigned slot;

	/* Room for one more segment. */
	if (until == TCP_DRAIN_ROOM) {
		/* The ring has room while it is not full. */
		if (endpoint->tcp.send_count < endpoint->tcp.send_capacity)
			return 1;

		/* The ring is full. */
		return 0;
	}

	/* No outstanding segment carries data; a FIN alone does not count. */
	for (index = 0; index < endpoint->tcp.send_count; index++) {
		slot = tcp_send_slot(endpoint, index);
		if (endpoint->tcp.send_queue[slot].length != 0)
			return 0;
	}

	/* Succeeded: nothing outstanding carries data. */
	return 1;
}

/*
 * Waits, for a bounded time, while a closing connection still needs the
 * peer to take some of what it sent.
 *
 * It ends when the condition holds, the connection has failed, or
 * TCP_CLOSE_DRAIN_MS has passed.  A kernel thread (the network worker
 * among them) does not wait: it is what would deliver the
 * acknowledgements.
 */
static void
tcp_close_drain(
	struct tcp_endpoint *endpoint,
	enum tcp_drain until)
{
	struct socket *socket = &endpoint->tcp.inet.socket;
	struct thread *thread = thread_current();
	uint64_t deadline;
	uint64_t sequence;
	unsigned long irq;

	/* Only a process may wait for the network. */
	if (thread == NULL || thread->proc == NULL || thread->proc == &process0)
		return;

	deadline = sched_ticks() + kern_ms_to_ticks(TCP_CLOSE_DRAIN_MS);
	irq = spin_lock_irqsave(&socket->lock);

	/* Waits while the condition does not hold on a connection still alive. */
	while (!tcp_drain_done(endpoint, until) &&
	    endpoint->tcp.state != TCP_CLOSED && socket->error == 0 &&
	    sched_ticks() < deadline) {
		sequence = waitq_sequence(&socket->send_waitq);
		(void)waitq_sleep(&socket->send_waitq, &socket->lock, sequence,
		    deadline, 0);
	}

	spin_unlock_irqrestore(&socket->lock, irq);
}

/*
 * Closes a connection when its last file goes away: sends the FIN, and
 * leaves the connection to finish closing by itself.
 *
 * The socket layer has already marked both directions shut, so the FIN is
 * sent here rather than through tcp_shutdown(), which would take the mark to
 * mean it had been sent.  A full retransmission ring is first given time to
 * make room for it.  close() does not wait for the peer to take what was
 * sent, as on BSD and Linux without SO_LINGER: a connection still closing
 * takes a reference of its own, so the retransmission timer sends the data
 * and the FIN again until they are taken, and the peer's FIN is
 * acknowledged through TIME_WAIT.  What it received and no one will read
 * is freed now.
 *
 * Procedure referenced: RFC 9293 section 3.10.4 (CLOSE call) and FreeBSD
 * 14.1 sys/netinet/tcp_usrreq.c (tcp_disconnect, the socket left to the
 * protocol once its descriptor is gone).
 */
static void
tcp_endpoint_close(
	struct socket *socket)
{
	struct tcp_endpoint *endpoint = tcp_endpoint(socket);
	enum tcp_state old_state;
	enum tcp_state closing_state;
	unsigned long irq;
	uint64_t now;
	int referenced;
	int closing;
	int unread;
	int resets;
	int slot;
	int error;

	/* A connection that has not sent its FIN owes one. */
	irq = spin_lock_irqsave(&socket->lock);

	old_state = endpoint->tcp.state;
	unread = 0;
	if (socket->receive_bytes != 0)
		unread = 1;

	spin_unlock_irqrestore(&socket->lock, irq);

	/*
	 * Data received and never read is lost with the file, and the peer is
	 * told so with a reset instead of a FIN (RFC 1122 section 4.2.2.13).
	 * The connection is then closed, and goes with its last reference.
	 */
	if (unread) {
		resets = tcp_abort_resets(old_state);
		if (resets) {
			tcp_abort_connection(endpoint);
			return;
		}
	}

	/* Makes room for the FIN, then sends it. */
	if (old_state == TCP_ESTABLISHED || old_state == TCP_CLOSE_WAIT) {
		tcp_close_drain(endpoint, TCP_DRAIN_ROOM);
		closing_state = old_state == TCP_CLOSE_WAIT ? TCP_LAST_ACK :
		    TCP_FIN_WAIT_1;
		irq = spin_lock_irqsave(&socket->lock);
		if (endpoint->tcp.state == old_state)
			endpoint->tcp.state = closing_state;
		spin_unlock_irqrestore(&socket->lock, irq);
		error = tcp_send_reliable(endpoint, TCP_FIN | TCP_ACK, NULL, NULL, 0, 0);
		if (error != 0) {
			irq = spin_lock_irqsave(&socket->lock);
			if (endpoint->tcp.state == closing_state)
				endpoint->tcp.state = old_state;
			spin_unlock_irqrestore(&socket->lock, irq);
			return;
		}
	}

	/*
	 * Only a connection past its FIN goes on alone; any other socket goes
	 * with its last reference, as before.
	 */
	closing = tcp_orphan_closing(old_state);
	if (!closing &&
	    old_state != TCP_ESTABLISHED &&
	    old_state != TCP_CLOSE_WAIT)
		return;

	/*
	 * Nor does one whose last reference is already going (a listener's
	 * unaccepted child dropped with it): that release frees it whatever
	 * is taken here.
	 */
	referenced = socket_tryref(socket);
	if (!referenced)
		return;

	/*
	 * Keeps the reference while the connection is still closing.  One in
	 * TIME_WAIT already needs a slot of the TIME_WAIT limit, without which
	 * it is freed now; one in FIN_WAIT_2 waits for the peer's FIN for a
	 * bounded time from now.
	 */
	now = sched_ticks();
	irq = spin_lock_irqsave(&socket->lock);

	closing = tcp_orphan_closing(endpoint->tcp.state);
	if (closing && endpoint->tcp.state == TCP_TIME_WAIT) {
		slot = tcp_time_wait_slot_take();
		if (slot) {
			endpoint->time_wait_slot = 1;
		} else {
			endpoint->tcp.state = TCP_CLOSED;
			endpoint->close_deadline = 0;
			tcp_forget_peer(endpoint);
			closing = 0;
		}
	}

	/*
	 * orphaned tells the timer and the input that the connection holds
	 * itself, and that its reference goes when it reaches CLOSED.
	 */
	if (closing) {
		endpoint->orphaned = 1;
		if (endpoint->tcp.state == TCP_FIN_WAIT_2)
			endpoint->close_deadline = now + kern_ms_to_ticks(TCP_FIN_WAIT_2_MS);
	}

	spin_unlock_irqrestore(&socket->lock, irq);

	/* A connection already closed goes with its last reference. */
	if (!closing) {
		socket_release(socket);
		return;
	}

	/* What it received and no one will read goes now. */
	tcp_receive_discard(endpoint);

	/* The network worker learns of a FIN_WAIT_2 deadline it did not sleep for. */
	net_worker_wakeup();
}

/*
 * Tells whether a connection in a state is dropped with a reset to its
 * peer rather than silently: one the peer has, or may have, taken as
 * synchronized, from SYN_RECEIVED until neither end has a FIN to send
 * (RFC 9293 section 3.10.4, ABORT).
 */
static int
tcp_abort_resets(
	enum tcp_state state)
{
	/* Each state in which the peer holds the connection open. */
	switch (state) {
	case TCP_SYN_RECEIVED:
	case TCP_ESTABLISHED:
	case TCP_FIN_WAIT_1:
	case TCP_FIN_WAIT_2:
	case TCP_CLOSE_WAIT:
	case TCP_CLOSING:
	case TCP_LAST_ACK:
		return 1;
	default:
		break;
	}

	/* Succeeded: the peer has no connection to be told of, or one in TIME_WAIT. */
	return 0;
}

/*
 * Drops a connection and tells its peer with a reset (RFC 9293 section
 * 3.10.4, ABORT): what was queued or is in flight is given up, the state
 * goes to CLOSED, and the reset follows everything this end sent, where
 * a peer that has taken all of it expects the next segment (RFC 5961
 * section 3.2).  A connection in any other state is left as it is.  The
 * caller holds no socket lock.
 *
 * Procedure referenced: Linux 6.12 net/ipv4/tcp.c (tcp_close: a socket
 * closed with data its user did not read is reset rather than closed
 * with a FIN) and net/ipv4/inet_connection_sock.c (inet_csk_listen_stop:
 * a listener's unaccepted children are disconnected, which resets them).
 */
static void
tcp_abort_connection(
	struct tcp_endpoint *endpoint)
{
	struct socket *socket = &endpoint->tcp.inet.socket;
	struct tcp_discard discard;
	unsigned long irq;
	uint32_t reset_sequence;
	int resets;

	/* Ends the connection, keeping the peer's address for the reset. */
	irq = spin_lock_irqsave(&socket->lock);

	resets = tcp_abort_resets(endpoint->tcp.state);
	if (!resets) {
		spin_unlock_irqrestore(&socket->lock, irq);
		return;
	}
	reset_sequence = tcp_sent_end_locked(endpoint);
	tcp_retransmit_reset(endpoint, &discard);
	endpoint->tcp.state = TCP_CLOSED;
	endpoint->tcp.active_connect_generation = 0;
	endpoint->tcp.connect_wait_deadline = 0;

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Frees what was queued to send, with the lock released. */
	tcp_discard_free(&discard);

	/* Tells the peer; a reset that is lost is answered later by the reset of a connection gone. */
	(void)tcp_send_segment_at(endpoint, reset_sequence, TCP_RST | TCP_ACK, NULL, 0);

	/* Forgets the peer, so the connection no longer matches its segments. */
	irq = spin_lock_irqsave(&socket->lock);

	tcp_forget_peer(endpoint);

	spin_unlock_irqrestore(&socket->lock, irq);
}

/*
 * Frees what an orphaned connection received and no one will read: its
 * receive queue and the segments it kept ahead of a gap.  The packets its
 * queue took beyond the default go back to the other connections, and its
 * buffer no longer grows.
 */
static void
tcp_receive_discard(
	struct tcp_endpoint *endpoint)
{
	struct socket *socket = &endpoint->tcp.inet.socket;
	struct packet_buf *packets;
	struct packet_buf *packet;
	unsigned long irq;
	unsigned index;

	/* Takes the queue and the kept segments, chained together, and shrinks the buffer back. */
	irq = spin_lock_irqsave(&socket->lock);

	packets = socket->receive_head;
	socket->receive_head = NULL;
	socket->receive_tail = NULL;
	socket->receive_packets = 0;
	socket->receive_jumbo = 0;
	socket->receive_bytes = 0;
	for (index = 0; index < endpoint->tcp.reorder_count; index++) {
		packet = endpoint->tcp.reorder[index];
		endpoint->tcp.reorder[index] = NULL;
		packet->next = packets;
		packets = packet;
	}
	endpoint->tcp.reorder_count = 0;
	endpoint->tcp.sack_recent_set = 0;
	endpoint->tcp.receive_auto = 0;
	endpoint->tcp.receive_tune_on = 0;
	(void)tcp_receive_packets_set_locked(endpoint, TCP_RECEIVE_PACKETS);

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Frees them with the lock released. */
	for (;;) {
		packet = packets;
		if (packet == NULL)
			break;
		packets = packet->next;
		packet_buf_free(packet);
	}
}

/*
 * Tells whether a state is one a connection whose file is closed goes on
 * closing in by itself: its FIN sent, CLOSED not yet reached.
 */
static int
tcp_orphan_closing(
	enum tcp_state state)
{
	/* Each state between this end's FIN and CLOSED. */
	switch (state) {
	case TCP_FIN_WAIT_1:
	case TCP_FIN_WAIT_2:
	case TCP_CLOSING:
	case TCP_LAST_ACK:
	case TCP_TIME_WAIT:
		return 1;
	default:
		break;
	}

	/* Succeeded: any other state has nothing left to finish. */
	return 0;
}

/*
 * Takes one of the TIME_WAIT limit's slots, and reports whether one was
 * left.
 */
static int
tcp_time_wait_slot_take(
	void)
{
	unsigned count;
	int exchanged;

	/* Adds one to the count, unless the limit is reached or another moved it meanwhile. */
	count = atomic_load_acquire(&tcp_time_wait_count);
	for (;;) {
		/* Every slot is taken. */
		if (count >= TCP_TIME_WAIT_MAX)
			return 0;

		exchanged = atomic_compare_exchange(&tcp_time_wait_count, &count, count + 1U);
		if (exchanged)
			break;
	}

	/* Succeeded: the slot is the caller's. */
	return 1;
}

/* Gives a slot of the TIME_WAIT limit back. */
static void
tcp_time_wait_slot_give(
	void)
{
	/* Subtracts one (adding the two's complement). */
	(void)atomic_fetch_add_relaxed(&tcp_time_wait_count, 0U - 1U);
}

/*
 * Moves a connection to TIME_WAIT for 2MSL from now, under the socket
 * lock.  An orphaned connection needs a slot of the TIME_WAIT limit; when
 * none is left it skips TIME_WAIT and is closed at once.
 */
static void
tcp_time_wait_enter_locked(
	struct tcp_endpoint *endpoint,
	uint64_t now)
{
	int slot;

	/* An orphaned connection over the limit goes straight to CLOSED. */
	if (endpoint->orphaned != 0 && endpoint->time_wait_slot == 0) {
		slot = tcp_time_wait_slot_take();
		if (!slot) {
			endpoint->tcp.state = TCP_CLOSED;
			endpoint->close_deadline = 0;
			tcp_forget_peer(endpoint);
			return;
		}

		endpoint->time_wait_slot = 1;
	}

	/* Waits out 2MSL. */
	endpoint->tcp.state = TCP_TIME_WAIT;
	endpoint->close_deadline = now + kern_ms_to_ticks(TCP_TIME_WAIT_MS);
}

/*
 * Moves a connection to FIN_WAIT_2, under the socket lock: an orphaned
 * one waits for the peer's FIN for TCP_FIN_WAIT_2_MS at most.
 */
static void
tcp_fin_wait_2_enter_locked(
	struct tcp_endpoint *endpoint,
	uint64_t now)
{
	/* Waits for the peer's FIN. */
	endpoint->tcp.state = TCP_FIN_WAIT_2;

	/* No one can read what an orphaned connection receives, so it does not wait for ever. */
	if (endpoint->orphaned != 0)
		endpoint->close_deadline = now + kern_ms_to_ticks(TCP_FIN_WAIT_2_MS);
}

/*
 * Ends TIME_WAIT, or an orphaned connection's wait in FIN_WAIT_2, once its
 * deadline has passed, under the socket lock.  Reports whether the
 * connection was closed.
 *
 * A connection whose file is still open keeps its peer, so its reader
 * still sees the end of the stream; an orphaned one forgets it, which
 * frees the four-tuple even before the endpoint goes.
 */
static int
tcp_close_deadline_expire_locked(
	struct tcp_endpoint *endpoint,
	uint64_t now)
{
	/* Nothing is due yet. */
	if (endpoint->close_deadline == 0 || endpoint->close_deadline > now)
		return 0;

	/* The deadline means nothing once the state has moved on. */
	endpoint->close_deadline = 0;
	if (endpoint->tcp.state != TCP_TIME_WAIT &&
	    (endpoint->tcp.state != TCP_FIN_WAIT_2 || endpoint->orphaned == 0))
		return 0;

	/* The connection is over. */
	endpoint->tcp.state = TCP_CLOSED;
	if (endpoint->orphaned != 0)
		tcp_forget_peer(endpoint);

	/* Succeeded: closed. */
	return 1;
}

/*
 * Drops an orphaned connection's own reference once it has reached
 * CLOSED, under the socket lock.  Reports whether the caller must release
 * it, after the lock.
 */
static int
tcp_orphan_settle_locked(
	struct tcp_endpoint *endpoint)
{
	/* Only an orphaned connection that has closed. */
	if (endpoint->orphaned == 0 || endpoint->tcp.state != TCP_CLOSED)
		return 0;

	/* It no longer holds itself. */
	endpoint->orphaned = 0;
	endpoint->close_deadline = 0;

	/* Succeeded: the caller releases the reference. */
	return 1;
}

/*
 * Releases an orphaned connection's own reference once it has reached
 * CLOSED.  The caller holds a reference of its own, so the endpoint
 * outlives this call.
 */
static void
tcp_orphan_release(
	struct tcp_endpoint *endpoint)
{
	struct socket *socket = &endpoint->tcp.inet.socket;
	unsigned long irq;
	int release;

	/* Settles the connection's reference. */
	irq = spin_lock_irqsave(&socket->lock);

	release = tcp_orphan_settle_locked(endpoint);

	spin_unlock_irqrestore(&socket->lock, irq);

	/* Drops it. */
	if (release)
		socket_release(socket);
}

/* Reports the readiness of a socket. */
static int
tcp_poll(
	struct socket *socket,
	short events,
	short *revents)
{
	struct tcp_endpoint *endpoint;
	short result;
	unsigned long irq;

	endpoint = tcp_endpoint(socket);
	result = 0;

	/* Rejects a missing socket or result. */
	if (socket == NULL || revents == NULL)
		return EINVAL;

	/* Derives readiness from the state under the socket lock. */
	irq = spin_lock_irqsave(&socket->lock);

	if (socket->error != 0)
		result |= POLLERR;
	if (endpoint->tcp.state == TCP_LISTEN) {
		/* A listener is readable when a child awaits accept. */
		if (endpoint->tcp.accept_head != NULL)
			result |= events & (POLLIN | POLLRDNORM);
	} else {
		/* Data, end of file, or a closed peer makes a connection readable. */
		if (socket->receive_head != NULL ||
		    socket->read_shutdown ||
		    endpoint->tcp.state == TCP_CLOSE_WAIT ||
		    endpoint->tcp.state == TCP_CLOSING ||
		    endpoint->tcp.state == TCP_TIME_WAIT ||
		    (endpoint->tcp.state == TCP_CLOSED &&
		     (endpoint->tcp.inet.inet_flags & INET_SOCKET_CONNECTED) != 0))
			result |= events & (POLLIN | POLLRDNORM);

		/*
		 * A connection is writable while the send ring has room: a
		 * write does not have to wait for everything already sent to
		 * be acknowledged, only for space to put one more segment.
		 */
		if (!socket->write_shutdown &&
		    (endpoint->tcp.state == TCP_ESTABLISHED ||
		     endpoint->tcp.state == TCP_CLOSE_WAIT) &&
		    endpoint->tcp.send_count < endpoint->tcp.send_capacity)
			result |= events & (POLLOUT | POLLWRNORM);
		if (endpoint->tcp.state == TCP_SYN_SENT && socket->error != 0)
			result |= events & (POLLOUT | POLLWRNORM);
		/*
		 * The connection hangs up when the peer's side is gone (its FIN
		 * or reset, or a read shutdown) or the socket is closing.  Our own
		 * SHUT_WR is not a hangup: it only stops POLLOUT above, so a
		 * client that sent a request and shut its side still sleeps until
		 * the answer comes (as Linux and FreeBSD do).
		 */
		if (socket->read_shutdown ||
		    endpoint->tcp.state == TCP_CLOSE_WAIT ||
		    endpoint->tcp.state == TCP_CLOSING ||
		    endpoint->tcp.state == TCP_TIME_WAIT ||
		    socket->lifecycle != SOCKET_OPEN)
			result |= POLLHUP;
	}

	if (socket->lifecycle != SOCKET_OPEN)
		result |= POLLHUP;

	spin_unlock_irqrestore(&socket->lock, irq);

	*revents = result;

	/* Reports the derived readiness. */
	return 0;
}

/* Finds the referenced connection or listener for an incoming segment. */
static struct tcp_endpoint *
tcp_lookup(
	const struct tcp_segment_addresses *addresses,
	uint16_t source_port,
	uint16_t destination_port)
{
	struct tcp_endpoint *endpoint;
	struct tcp_endpoint *wildcard;
	unsigned long irq;
	unsigned long socket_irq;
	uint16_t local_port;
	int match;
	int referenced;

	wildcard = NULL;
	irq = spin_lock_irqsave(&tcp_registry_lock);

	/* Checks the last matched connection before walking the list. */
	if (tcp_lookup_last != NULL) {
		endpoint = tcp_lookup_last;
		socket_irq = spin_lock_irqsave(
		    &endpoint->tcp.inet.socket.lock);
		match = tcp_connection_matches(endpoint, addresses, source_port, destination_port);
		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);
		if (match)
			goto found;
	}

	/*
	 * A connection matches on the full four-tuple.  The port is looked at
	 * before the lock is taken: a socket on another port is passed by
	 * without it, and its port is read again under the lock.
	 */
	for (endpoint = tcp_sockets; endpoint != NULL; endpoint = endpoint->next) {
		local_port = __atomic_load_n(&endpoint->tcp.inet.local_port, __ATOMIC_RELAXED);
		if (local_port != destination_port)
			continue;

		/* The addresses and the state, still. */
		socket_irq = spin_lock_irqsave(
		    &endpoint->tcp.inet.socket.lock);
		match = tcp_connection_matches(endpoint, addresses, source_port, destination_port);
		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);
		if (match) {
			tcp_lookup_last = endpoint;
			goto found;
		}
	}

	/* A listener matches on the port, preferring an exact address. */
	for (endpoint = tcp_sockets; endpoint != NULL; endpoint = endpoint->next) {
		local_port = __atomic_load_n(&endpoint->tcp.inet.local_port, __ATOMIC_RELAXED);
		if (local_port != destination_port)
			continue;

		/* The address and the state, still. */
		socket_irq = spin_lock_irqsave(
		    &endpoint->tcp.inet.socket.lock);
		match = tcp_listener_matches(endpoint, addresses, destination_port);
		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);
		if (match == TCP_MATCH_EXACT)
			goto found;
		if (match == TCP_MATCH_WILDCARD)
			wildcard = endpoint;
	}

	endpoint = wildcard;
found:
	/* References the match unless it is being closed. */
	if (endpoint != NULL) {
		referenced = socket_tryref(&endpoint->tcp.inet.socket);
		if (!referenced) {
			if (tcp_lookup_last == endpoint)
				tcp_lookup_last = NULL;
			endpoint = NULL;
		}
	}

	spin_unlock_irqrestore(&tcp_registry_lock, irq);

	/* Reports the referenced endpoint, or NULL. */
	return endpoint;
}

/*
 * Tells whether a connection is the one a segment belongs to, under the
 * socket lock: its ports, its peer, and its local address (or none yet),
 * of the segment's family.
 */
static int
tcp_connection_matches(
	const struct tcp_endpoint *endpoint,
	const struct tcp_segment_addresses *addresses,
	uint16_t source_port,
	uint16_t destination_port)
{
	int accepts;
	int same;
	int unspecified;

	/* A connection, on the ports. */
	if (endpoint->tcp.state == TCP_CLOSED ||
	    endpoint->tcp.state == TCP_LISTEN ||
	    endpoint->tcp.inet.local_port != destination_port ||
	    endpoint->tcp.inet.remote_port != source_port)
		return 0;

	/* An IPv4 segment: a socket that speaks IPv4, with the addresses. */
	if (addresses->family == AF_INET) {
		accepts = inet_socket_accepts_ipv4(&endpoint->tcp.inet);
		if (!accepts || endpoint->tcp.inet.remote_address != addresses->source)
			return 0;
		if (endpoint->tcp.inet.local_address != 0 &&
		    endpoint->tcp.inet.local_address != addresses->destination)
			return 0;
		return 1;
	}

	/* An IPv6 one: a socket that speaks IPv6, with the addresses. */
	accepts = inet_socket_accepts_ipv6(&endpoint->tcp.inet);
	if (!accepts)
		return 0;

	/* The remote address must be the segment's source. */
	same = in6_equal(&endpoint->tcp.inet.remote6, &addresses->source6);
	if (!same)
		return 0;

	/* The local address must be the segment's destination, or unspecified. */
	unspecified = in6_is_unspecified(&endpoint->tcp.inet.local6);
	same = in6_equal(&endpoint->tcp.inet.local6, &addresses->destination6);
	if (!unspecified && !same)
		return 0;

	/* Succeeded: the segment's connection. */
	return 1;
}

/*
 * Tells how a listener matches a segment, under the socket lock: not, on
 * the wildcard address, or on the exact one, of the segment's family (an
 * IPv6 listener that takes IPv4 too matches IPv4 segments on [::]).
 */
static int
tcp_listener_matches(
	const struct tcp_endpoint *endpoint,
	const struct tcp_segment_addresses *addresses,
	uint16_t destination_port)
{
	int accepts;
	int same;
	int unspecified;

	/* A listener on the port. */
	if (endpoint->tcp.state != TCP_LISTEN ||
	    endpoint->tcp.inet.local_port != destination_port)
		return TCP_MATCH_NONE;

	/* An IPv4 segment: a listener that takes IPv4, on its address or the wildcard. */
	if (addresses->family == AF_INET) {
		accepts = inet_socket_accepts_ipv4(&endpoint->tcp.inet);
		if (!accepts)
			return TCP_MATCH_NONE;

		/* The listener's own address is an exact match. */
		if (endpoint->tcp.inet.local_address == addresses->destination)
			return TCP_MATCH_EXACT;

		/* A listener on the wildcard address matches too. */
		if (endpoint->tcp.inet.local_address == 0)
			return TCP_MATCH_WILDCARD;

		/* Any other address does not match. */
		return TCP_MATCH_NONE;
	}

	/* An IPv6 one: a listener that takes IPv6, on its address or [::]. */
	accepts = inet_socket_accepts_ipv6(&endpoint->tcp.inet);
	if (!accepts)
		return TCP_MATCH_NONE;

	/* The listener's own address is an exact match. */
	same = in6_equal(&endpoint->tcp.inet.local6, &addresses->destination6);
	if (same)
		return TCP_MATCH_EXACT;

	/* An unspecified address is a wildcard match. */
	unspecified = in6_is_unspecified(&endpoint->tcp.inet.local6);
	if (unspecified)
		return TCP_MATCH_WILDCARD;

	/* Succeeded: another address. */
	return TCP_MATCH_NONE;
}

/*
 * Answers a SYN that reached a listener: with a half-open child, or with a
 * SYN cookie and no child at all.  A SYN with a valid Fast Open cookie and
 * data has its data taken by the child (*packet is then NULL), which goes
 * to the accept queue at once, still in SYN_RECEIVED.
 */
static struct tcp_endpoint *
tcp_passive_syn(
	struct tcp_endpoint *listener,
	const struct tcp_segment_addresses *addresses,
	uint16_t source_port,
	const struct tcp_syn_offer *offer,
	struct packet_buf **packet)
{
	struct socket *created;
	struct tcp_endpoint *child;
	struct packet_buf *data;
	uint8_t cookie[TCP_FASTOPEN_COOKIE_BYTES];
	unsigned long irq;
	unsigned cookies;
	unsigned fastopen;
	void *pulled;
	int listening;
	int half_full;
	int full;
	int use_cookie;
	int tfo_listener;
	int tfo_cookie;
	int tfo_valid;
	int tfo_data;
	int error;

	/* Where the listener's backlog stands, and whether it takes Fast Open. */
	irq = spin_lock_irqsave(&listener->tcp.inet.socket.lock);

	listening = listener->tcp.state == TCP_LISTEN;
	half_full = listener->tcp.half_open_count >= listener->tcp.listen_backlog;
	full = listener->tcp.half_open_count + listener->tcp.accept_count >= listener->tcp.listen_backlog;
	tfo_listener = listener->tcp.tfo_on != 0;

	spin_unlock_irqrestore(&listener->tcp.inet.socket.lock, irq);

	/* A socket no longer listening takes nothing. */
	if (!listening)
		return NULL;

	/*
	 * A SYN cookie under net.tcp.syncookies: when the half-open
	 * connections alone fill the backlog, never because the application
	 * accepts slowly (or always, to test them).
	 */
	cookies = tcp_syncookies_mode;
	use_cookie = 0;
	if (cookies == TCP_SYNCOOKIES_ALWAYS)
		use_cookie = 1;
	else if (cookies == TCP_SYNCOOKIES_ON && half_full)
		use_cookie = 1;

	/* A cookie answer keeps no state. */
	if (use_cookie) {
		tcp_syncookie_send(listener, addresses, source_port, offer);
		return NULL;
	}

	/* A backlog that the connections waiting for accept(2) fill drops the SYN; the peer sends it again. */
	if (full)
		return NULL;

	/*
	 * Fast Open (RFC 7413 section 4.2.2), for a listener that set
	 * TCP_FASTOPEN while net.tcp.fastopen allows the server, and a SYN
	 * with the option: the SYN-ACK gives the client's cookie made afresh,
	 * and the SYN's data is taken when its cookie checks and the system's
	 * Fast Open connections still waiting for their handshake leave room.
	 */
	fastopen = tcp_fastopen_mode;
	tfo_cookie = 0;
	tfo_valid = 0;
	if (tfo_listener && (fastopen & TCP_FASTOPEN_SERVER) != 0 && offer->fastopen) {
		tfo_valid = tcp_fastopen_server_cookie(addresses, offer, cookie);
		tfo_cookie = 1;
	}

	/* Data on the SYN counts against the limit of pending Fast Open connections. */
	tfo_data = 0;
	if (tfo_valid && offer->data_length != 0)
		tfo_data = tcp_fastopen_pending_take();

	/* Creates the child socket, of the listener's family. */
	error = socket_create(listener->tcp.inet.family, SOCK_STREAM, IPPROTO_TCP, &created);
	if (error != 0) {
		if (tfo_data)
			atomic_fetch_add_relaxed(&tcp_fastopen_pending, 0U - 1U);

		/* Fails with nothing created. */
		return NULL;
	}

	/* The new socket's endpoint is the child connection. */
	child = tcp_endpoint(created);

	/* The listener must still listen and have backlog room. */
	irq = spin_lock_irqsave(&listener->tcp.inet.socket.lock);

	if (listener->tcp.state != TCP_LISTEN ||
	    listener->tcp.half_open_count + listener->tcp.accept_count >=
	    listener->tcp.listen_backlog) {
		spin_unlock_irqrestore(&listener->tcp.inet.socket.lock, irq);
		socket_release(created);
		if (tfo_data)
			atomic_fetch_add_relaxed(&tcp_fastopen_pending, 0U - 1U);

		/* Fails with the socket released. */
		return NULL;
	}

	/* The child takes what the SYN offers and what the listener passes on. */
	tcp_child_inherit_locked(child, listener, addresses, source_port, offer);

	/* Its Fast Open: the cookie its SYN-ACK gives, and whether it took the SYN's data. */
	if (tfo_cookie) {
		child->tcp.tfo_on = 1;
		child->tcp.tfo_option = 1;
		child->tcp.tfo_cookie_length = (uint8_t)TCP_FASTOPEN_COOKIE_BYTES;
		kern_memcpy(child->tcp.tfo_cookie, cookie, TCP_FASTOPEN_COOKIE_BYTES);
		child->tcp.counters.fastopen_cookies_sent++;
	}

	/* Counts a SYN that offered a cookie but whose data was not accepted early. */
	if (offer->fastopen && offer->cookie_length != 0 && !tfo_data)
		child->tcp.counters.fastopen_fallbacks++;

	/* Early data marks the child as one that took Fast Open data. */
	if (tfo_data) {
		child->tcp.tfo_syn_data = 1;
		child->tcp.tfo_early = 1;
		child->tcp.tfo_pending = 1;
	}

	/* Queues the child as half open on the listener. */
	child->tcp.queue_next = listener->tcp.half_open_head;
	listener->tcp.half_open_head = &child->tcp;
	listener->tcp.half_open_count++;

	spin_unlock_irqrestore(&listener->tcp.inet.socket.lock, irq);

	/*
	 * The SYN's data, taken: the child's receive queue holds it and
	 * receive_next moves past it, so the SYN-ACK acknowledges it (RFC
	 * 7413 section 4.2.2, step 4).  No one else sees the child yet.
	 */
	if (tfo_data) {
		data = *packet;
		*packet = NULL;
		pulled = packet_buf_pull(data, offer->header_length);
		if (pulled == NULL)
			packet_buf_free(data);
		else
			(void)socket_enqueue_stream_advance(&child->tcp.inet.socket, data, &child->tcp.receive_next);

		/* Counted as data that came, and as Fast Open's. */
		irq = spin_lock_irqsave(&child->tcp.inet.socket.lock);

		child->tcp.counters.data_bytes_in += offer->data_length;
		child->tcp.counters.fastopen_data_accepted++;
		child->tcp.last_data_in_ticks = sched_ticks();

		spin_unlock_irqrestore(&child->tcp.inet.socket.lock, irq);
	}

	/* Answers with a SYN-ACK, dropping the child when that fails. */
	irq = spin_lock_irqsave(&child->tcp.inet.socket.lock);

	child->tcp.state = TCP_SYN_RECEIVED;

	spin_unlock_irqrestore(&child->tcp.inet.socket.lock, irq);

	/* Sends the SYN-ACK. */
	error = tcp_send_reliable(child, TCP_SYN | TCP_ACK, NULL, NULL, 0, 0);
	if (error != 0) {
		tcp_listener_remove(child);
		irq = spin_lock_irqsave(&child->tcp.inet.socket.lock);

		tcp_fastopen_pending_give_locked(child);

		spin_unlock_irqrestore(&child->tcp.inet.socket.lock, irq);
		socket_release(created);
		return NULL;
	}

	/* A child that took the SYN's data goes to accept(2) now, before its handshake ends. */
	if (tfo_data)
		tcp_listener_established(child);

	/* Reports the half-open child. */
	return child;
}

/*
 * Gives a new child of a listener what a SYN offers and what the listener
 * passes on: its addresses and ports, the peer's options, ECN, its initial
 * sequence number, and the listener's timeouts, options and buffers.  The
 * caller holds the listener's lock; the child is not yet where a segment
 * finds it.
 */
static void
tcp_child_inherit_locked(
	struct tcp_endpoint *child,
	struct tcp_endpoint *listener,
	const struct tcp_segment_addresses *addresses,
	uint16_t source_port,
	const struct tcp_syn_offer *offer)
{
	unsigned packets;
	unsigned user_mss;

	/* The child inherits the listener's address, options, and timeouts. */
	tcp_child_addresses(child, listener, addresses);
	child->tcp.inet.local_port = listener->tcp.inet.local_port;
	child->tcp.inet.remote_port = source_port;
	child->tcp.inet.ifindex = listener->tcp.inet.ifindex;
	child->tcp.inet.inet_flags = INET_SOCKET_BOUND | INET_SOCKET_CONNECTED;
	child->tcp.receive_next = offer->sequence + 1U;
	child->tcp.peer_mss = offer->mss;

	/* A SYN that offers window scaling is answered with the option, and both ends then scale (RFC 7323). */
	if (offer->wscale >= 0) {
		child->tcp.wscale_offered = 1;
		child->tcp.wscale_on = 1;
		child->tcp.peer_wscale = (uint8_t)offer->wscale;
		child->tcp.receive_wscale = TCP_RECEIVE_WSCALE;
	}

	/* A SYN that offers selective acknowledgements is answered with SACK-Permitted, and both ends use them. */
	child->tcp.sack_offered = (uint8_t)(offer->sack != 0);
	child->tcp.sack_on = (uint8_t)(offer->sack != 0);

	/*
	 * A SYN that offers timestamps, while net.tcp.timestamps is on, is
	 * answered with them, echoing its TSval, and both ends use them.
	 */
	if (offer->timestamps && tcp_timestamps_enabled != 0) {
		child->tcp.ts_offered = 1;
		child->tcp.ts_on = 1;
		child->tcp.ts_recent = offer->timestamp;
		child->tcp.ts_recent_ticks = sched_ticks();
		child->tcp.ts_offset = tcp_timestamp_offset(child);
		atomic_store_release(&child->tcp.ts_last_sent, tcp_timestamp_now(child));
	}

	/* ECN as the SYN asks and net.tcp.ecn allows. */
	tcp_ecn_passive_syn(child, offer->ecn);

	/* The initial sequence number, from the clock and the four-tuple just set. */
	child->tcp.send_next = tcp_initial_sequence(child);
	child->tcp.send_unacknowledged = child->tcp.send_next;
	child->tcp.listener = &listener->tcp;
	child->tcp.inet.socket.receive_timeout_ticks =
	    listener->tcp.inet.socket.receive_timeout_ticks;
	child->tcp.inet.socket.send_timeout_ticks =
	    listener->tcp.inet.socket.send_timeout_ticks;
	child->tcp.maxunack = listener->tcp.maxunack;
	child->tcp.maxunack_seconds = listener->tcp.maxunack_seconds;

	/*
	 * The congestion control the listener chose with TCP_CONGESTION, or
	 * else the system's default now (net.tcp.congestion), as Linux gives
	 * an accepted connection: the listener's own was the default when it
	 * was made, which may since have changed.
	 */
	child->tcp.cc = tcp_cc_default();
	child->tcp.cc_chosen = listener->tcp.cc_chosen;
	if (listener->tcp.cc_chosen != 0)
		child->tcp.cc = listener->tcp.cc;

	/* Takes the listener's keepalive settings. */
	child->tcp.keepalive_idle = listener->tcp.keepalive_idle;
	child->tcp.keepalive_idle_ms = listener->tcp.keepalive_idle_ms;
	child->tcp.keepalive_interval = listener->tcp.keepalive_interval;
	child->tcp.keepalive_interval_ms = listener->tcp.keepalive_interval_ms;
	child->tcp.keepalive_count = listener->tcp.keepalive_count;
	child->tcp.inet.tos = listener->tcp.inet.tos;
	child->tcp.inet.tclass = listener->tcp.inet.tclass;
	user_mss = atomic_load_acquire(&listener->tcp.user_mss);
	atomic_store_release(&child->tcp.user_mss, user_mss);
	child->tcp.inet.socket.reuse_address =
	    listener->tcp.inet.socket.reuse_address;
	child->tcp.inet.bind_reuse_address =
	    listener->tcp.inet.bind_reuse_address;

	/*
	 * A receive buffer SO_RCVBUF set on the listener is the child's too,
	 * fixed as the listener's is (BSD and Linux pass it on the same way);
	 * the child is not yet where a segment finds it.
	 */
	if (TCP_RECEIVE_AUTO != 0U && listener->tcp.receive_auto == 0) {
		child->tcp.receive_auto = 0;
		child->tcp.inet.socket.receive_hiwat_bytes = listener->tcp.inet.socket.receive_hiwat_bytes;
		packets = (unsigned)((child->tcp.inet.socket.receive_hiwat_bytes + SOCKET_STREAM_PACKET_BYTES - 1U) /
		    SOCKET_STREAM_PACKET_BYTES);
		(void)tcp_receive_packets_set_locked(child, packets);
	}

	/* A send buffer SO_SNDBUF set on the listener is the child's too, fixed in the same way. */
	if (TCP_SEND_AUTO != 0U && listener->tcp.send_auto == 0) {
		child->tcp.send_auto = 0;
		child->tcp.inet.socket.send_hiwat_bytes = listener->tcp.inet.socket.send_hiwat_bytes;
	}
}

/*
 * Sets TCP_FASTOPEN on a socket, by FreeBSD's rules: EPERM while
 * net.tcp.fastopen allows neither side, or on a listener while it does
 * not allow the server; EINVAL on a socket past connecting.  The struct's
 * key, given to a socket that will connect, is kept for its SYN.
 */
static int
tcp_fastopen_set(
	struct tcp_endpoint *endpoint,
	const void *value,
	socklen_t length)
{
	struct tcp_fastopen argument;
	unsigned long irq;
	unsigned mode;
	int full;
	int error;

	/* An int at least, or the whole struct. */
	if (value == NULL || length < sizeof(int))
		return EINVAL;

	/* Reads the argument: an int, or the whole struct. */
	kern_memset(&argument, 0, sizeof(argument));
	full = length >= sizeof(argument);
	if (full)
		kern_memcpy(&argument, value, sizeof(argument));
	else
		kern_memcpy(&argument.enable, value, sizeof(int));

	/* Nothing while net.tcp.fastopen allows neither side. */
	mode = tcp_fastopen_mode;
	if ((mode & (TCP_FASTOPEN_CLIENT | TCP_FASTOPEN_SERVER)) == 0)
		return EPERM;

	/* Only a socket that has not begun connecting, or a listener while the server is allowed. */
	irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

	error = 0;
	if (endpoint->tcp.state != TCP_CLOSED && endpoint->tcp.state != TCP_LISTEN)
		error = EINVAL;
	else if (argument.enable != 0 && endpoint->tcp.state == TCP_LISTEN && (mode & TCP_FASTOPEN_SERVER) == 0)
		error = EPERM;

	/* Applies the option. */
	if (error == 0) {
		endpoint->tcp.tfo_on = (uint8_t)(argument.enable != 0);
		endpoint->tcp.tfo_psk_set = 0;
		if (argument.enable != 0 && full && endpoint->tcp.state == TCP_CLOSED) {
			kern_memcpy(endpoint->tcp.tfo_psk, argument.psk, TCP_FASTOPEN_PSK_LEN);
			endpoint->tcp.tfo_psk_set = 1;
		}
	}

	spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, irq);

	/* Refused. */
	if (error != 0)
		return error;

	/* Succeeded: the switch is set. */
	return 0;
}

/*
 * Looks a server up in the client's Fast Open cache: its cookie and
 * segment size.  Reports whether it has a cookie Fast Open may use now
 * (none, or a path that failed recently, is a plain handshake that asks
 * for one).
 */
static int
tcp_fastopen_cache_lookup(
	struct tcp_endpoint *endpoint,
	uint8_t cookie[TCP_FASTOPEN_MAX_COOKIE_LEN],
	uint8_t *cookie_length,
	uint32_t *mss)
{
	struct tcp_fastopen_server *server;
	unsigned long irq;
	uint64_t now;
	int usable;

	/* The server's entry, if the cache has it, and whether its cookie may go now. */
	usable = 0;
	*cookie_length = 0;
	*mss = 0;
	now = sched_ticks();
	irq = spin_lock_irqsave(&tcp_fastopen_lock);

	server = tcp_fastopen_cache_find_locked(endpoint);
	if (server != NULL) {
		server->used_ticks = now;
		if (server->disabled_until != 0 && now >= server->disabled_until)
			server->disabled_until = 0;

		/* Hands out the cookie unless the server is disabled. */
		if (server->disabled_until == 0 && server->cookie_length != 0) {
			kern_memcpy(cookie, server->cookie, server->cookie_length);
			*cookie_length = server->cookie_length;
			*mss = server->mss;
			usable = 1;
		}
	}

	spin_unlock_irqrestore(&tcp_fastopen_lock, irq);

	/* Succeeded: whether a cookie was found. */
	return usable;
}

/*
 * Notes what a server's SYN-ACK said in the client's Fast Open cache: the
 * cookie and segment size it gave, or (cookie_length 0 with disable) that
 * Fast Open to it failed, which it goes without for
 * TCP_FASTOPEN_DISABLE_MS (RFC 7413 section 4.1.3.1).  A server not yet
 * cached takes the least recently used entry.
 */
static void
tcp_fastopen_cache_update(
	struct tcp_endpoint *endpoint,
	const uint8_t *cookie,
	uint8_t cookie_length,
	uint32_t mss,
	int disable)
{
	struct tcp_fastopen_server *server;
	unsigned long irq;
	unsigned index;
	uint64_t now;

	/* The server's entry, or the free or least recently used one for it. */
	now = sched_ticks();
	irq = spin_lock_irqsave(&tcp_fastopen_lock);

	server = tcp_fastopen_cache_find_locked(endpoint);
	if (server == NULL) {
		server = &tcp_fastopen_cache[0];
		for (index = 1; index < TCP_FASTOPEN_CACHE_SIZE; index++) {
			if (server->family != 0 && (tcp_fastopen_cache[index].family == 0 ||
			    tcp_fastopen_cache[index].used_ticks < server->used_ticks))
				server = &tcp_fastopen_cache[index];
		}

		/* Starts the entry over for this server. */
		kern_memset(server, 0, sizeof(*server));
		server->family = inet_socket_speaks_ipv6(&endpoint->tcp.inet) ? AF_INET6 : AF_INET;
		server->address = endpoint->tcp.inet.remote_address;
		server->address6 = endpoint->tcp.inet.remote6;
		server->port = endpoint->tcp.inet.remote_port;
	}

	/* What the SYN-ACK said. */
	server->used_ticks = now;
	if (disable) {
		server->cookie_length = 0;
		server->mss = 0;
		if (server->disabled_until == 0)
			server->disabled_until = now + kern_ms_to_ticks(TCP_FASTOPEN_DISABLE_MS);
	} else if (cookie_length != 0) {
		kern_memcpy(server->cookie, cookie, cookie_length);
		server->cookie_length = cookie_length;
		server->mss = mss;
		server->disabled_until = 0;
	}

	spin_unlock_irqrestore(&tcp_fastopen_lock, irq);
}

/* Finds a connection's server in the client's Fast Open cache (NULL: not cached); under tcp_fastopen_lock. */
static struct tcp_fastopen_server *
tcp_fastopen_cache_find_locked(
	struct tcp_endpoint *endpoint)
{
	struct tcp_fastopen_server *server;
	unsigned family;
	unsigned index;
	int same;

	/* The family, then each entry of it with the same address and port. */
	family = inet_socket_speaks_ipv6(&endpoint->tcp.inet) ? AF_INET6 : AF_INET;
	for (index = 0; index < TCP_FASTOPEN_CACHE_SIZE; index++) {
		server = &tcp_fastopen_cache[index];
		if (server->family != family || server->port != endpoint->tcp.inet.remote_port)
			continue;

		/* Compares the address by its family. */
		if (family == AF_INET6)
			same = in6_equal(&server->address6, &endpoint->tcp.inet.remote6);
		else
			same = server->address == endpoint->tcp.inet.remote_address;

		/* The entry with the same address is the server's. */
		if (same)
			return server;
	}

	/* Not cached. */
	return NULL;
}

/*
 * Makes the data of a client's Fast Open SYN, which the SYN-ACK did not
 * acknowledge, the connection's first segment, unsent for the output retry
 * to send at once: the SYN's entry, the only one, loses its SYN and the
 * sequence number it took.  Its next sending is a resend, never timed.
 * Under the socket lock.
 */
static void
tcp_fastopen_unsend_locked(
	struct tcp_endpoint *endpoint)
{
	struct tcp_pending *entry;

	/* The SYN's entry becomes a data segment after the SYN. */
	entry = &endpoint->tcp.send_queue[endpoint->tcp.send_first];
	entry->sequence++;
	entry->advance--;
	entry->flags = TCP_ACK | TCP_PSH;
	entry->rewound = 1;
	entry->retransmitted = 1;
	entry->sacked = 0;
	entry->lost = 0;

	/* While a thread is sending, the timer resends it at once instead (as a Packet Too Big's rewind does). */
	if (endpoint->tcp.send_flushing != 0) {
		endpoint->tcp.retransmit_immediate = TCP_IMMEDIATE_PROBE;
		endpoint->tcp.retransmit_deadline = sched_ticks();
		return;
	}

	/* Marks every queued segment as not yet sent. */
	endpoint->tcp.send_unsent = endpoint->tcp.send_count;

	/* No timer runs for it until it goes; the output retry sends it on the network worker's next pass. */
	endpoint->tcp.retransmit_deadline = 0;
	endpoint->tcp.retransmit_count = 0;
	endpoint->tcp.retransmit_since = 0;
	endpoint->tcp.retransmit_refused = 0;
	endpoint->tcp.retransmit_immediate = 0;
	endpoint->tcp.output_retry_on_pass = 1;
	endpoint->tcp.output_retry_deadline = sched_ticks();
}

/*
 * Reads a SYN's Fast Open option (RFC 7413 section 4.1.1: kind 34, length
 * 2 for a request or 6 to 18, even, with a cookie).  Reports whether the
 * segment carries a valid one, and its cookie (cookie_length 0: a
 * request); one with an invalid length is ignored, as the RFC says.
 */
static int
tcp_fastopen_option(
	const struct tcp_wire *tcp,
	size_t header_length,
	uint8_t cookie[TCP_FASTOPEN_MAX_COOKIE_LEN],
	uint8_t *cookie_length)
{
	const uint8_t *options;
	size_t length;
	size_t at;
	uint8_t kind;
	uint8_t size;

	/* The options between the fixed header and the data. */
	options = (const uint8_t *)(tcp + 1);
	length = header_length - sizeof(*tcp);
	*cookie_length = 0;

	/* Each option in turn until the Fast Open option is found or the options end. */
	at = 0;
	while (at < length) {
		kind = options[at];

		/* The end of the options. */
		if (kind == TCP_OPTION_END)
			break;

		/* A padding byte is a single byte long. */
		if (kind == TCP_OPTION_NOP) {
			at++;
			continue;
		}

		/* An option with a length: one that does not fit ends the list. */
		if (at + 1U >= length)
			break;

		/* Reads the option's length; one too short or running past the options ends the list. */
		size = options[at + 1U];
		if (size < 2U || at + size > length)
			break;

		/* The Fast Open option, a request or a cookie of a valid length. */
		if (kind == TCP_OPTION_FASTOPEN) {
			if (size == 2U)
				return 1;

			/* Only a cookie of an even length in range is valid. */
			if (size < 2U + TCP_FASTOPEN_MIN_COOKIE_LEN || size > 2U + TCP_FASTOPEN_MAX_COOKIE_LEN ||
			    (size & 1U) != 0)
				return 0;
			*cookie_length = (uint8_t)(size - 2U);
			kern_memcpy(cookie, &options[at + 2U], *cookie_length);
			return 1;
		}

		/* Any other option is skipped by its length. */
		at += size;
	}

	/* None. */
	return 0;
}

/*
 * Makes a client's Fast Open cookie under the server's current key, and
 * tells whether the cookie the SYN carries checks under that key or the
 * one before it (RFC 7413 section 4.1.2).  The key is made at the first
 * call and replaced every TCP_FASTOPEN_KEY_PERIOD_MS.
 */
static int
tcp_fastopen_server_cookie(
	const struct tcp_segment_addresses *addresses,
	const struct tcp_syn_offer *offer,
	uint8_t cookie[TCP_FASTOPEN_COOKIE_BYTES])
{
	uint8_t key[TCP_SIPHASH_KEY_BYTES];
	uint8_t fresh[TCP_SIPHASH_KEY_BYTES];
	uint8_t previous[TCP_SIPHASH_KEY_BYTES];
	uint8_t old_cookie[TCP_FASTOPEN_COOKIE_BYTES];
	unsigned long irq;
	unsigned count;
	uint64_t now;
	uint64_t period;
	int stale;
	int made;
	int same;
	int valid;
	int error;

	/* A key made beforehand, in case the current one is missing or old (the generator is not called under the lock). */
	error = kern_random_read(fresh, sizeof(fresh), 0);
	made = error == 0;

	/* The current key and the one before it, replaced when old. */
	now = sched_ticks();
	period = kern_ms_to_ticks(TCP_FASTOPEN_KEY_PERIOD_MS);
	irq = spin_lock_irqsave(&tcp_fastopen_lock);

	stale = tcp_fastopen_key_count == 0 || now - tcp_fastopen_key_ticks >= period;
	if (stale && made) {
		kern_memcpy(tcp_fastopen_keys[1], tcp_fastopen_keys[0], TCP_SIPHASH_KEY_BYTES);
		kern_memcpy(tcp_fastopen_keys[0], fresh, TCP_SIPHASH_KEY_BYTES);
		if (tcp_fastopen_key_count < 2U)
			tcp_fastopen_key_count++;

		/* Records when the key was rotated. */
		tcp_fastopen_key_ticks = now;
	}

	/* Takes copies of both keys to use after the lock is released. */
	count = tcp_fastopen_key_count;
	kern_memcpy(key, tcp_fastopen_keys[0], TCP_SIPHASH_KEY_BYTES);
	kern_memcpy(previous, tcp_fastopen_keys[1], TCP_SIPHASH_KEY_BYTES);

	spin_unlock_irqrestore(&tcp_fastopen_lock, irq);

	/* No key yet (the generator failed): no cookie, and none checks. */
	valid = 0;
	if (count == 0) {
		kern_memset(cookie, 0, TCP_FASTOPEN_COOKIE_BYTES);
		kern_memset_explicit(fresh, 0, sizeof(fresh));
		return 0;
	}

	/* The cookie under the current key, and whether the SYN's is it or the one under the key before. */
	tcp_fastopen_address_cookie(key, addresses, cookie);
	if (offer->cookie_length == TCP_FASTOPEN_COOKIE_BYTES) {
		same = kern_memcmp(offer->cookie, cookie, TCP_FASTOPEN_COOKIE_BYTES) == 0;
		if (same)
			valid = 1;

		/* Accepts a cookie the previous key made. */
		if (!same && count > 1U) {
			tcp_fastopen_address_cookie(previous, addresses, old_cookie);
			same = kern_memcmp(offer->cookie, old_cookie, TCP_FASTOPEN_COOKIE_BYTES) == 0;
			if (same)
				valid = 1;
		}
	}

	/* Clears the keys off the stack. */
	kern_memset_explicit(key, 0, sizeof(key));
	kern_memset_explicit(previous, 0, sizeof(previous));
	kern_memset_explicit(fresh, 0, sizeof(fresh));

	/* Succeeded: whether the SYN's cookie checks. */
	return valid;
}

/* Makes the Fast Open cookie of a SYN's sender: SipHash-2-4 of its address (4 or 16 bytes) under a key, as FreeBSD makes it. */
static void
tcp_fastopen_address_cookie(
	const uint8_t key[TCP_SIPHASH_KEY_BYTES],
	const struct tcp_segment_addresses *addresses,
	uint8_t cookie[TCP_FASTOPEN_COOKIE_BYTES])
{
	uint8_t address[4];

	/* The peer's IPv6 address, or its IPv4 address in network byte order. */
	if (addresses->family == AF_INET6) {
		tcp_siphash24(key, addresses->source6.s6_addr, 16U, cookie);
		return;
	}

	/* An IPv4 peer is hashed as its four address bytes. */
	wire_put32(address, addresses->source);
	tcp_siphash24(key, address, sizeof(address), cookie);
}

/*
 * Takes a place among the Fast Open connections waiting for their
 * handshake.  Reports whether there was one (within
 * TCP_FASTOPEN_PENDING_MAX); without one, the SYN's data is not taken.
 */
static int
tcp_fastopen_pending_take(
	void)
{
	unsigned count;
	int exchanged;

	/* Adds one while the count stays within the limit, by compare and exchange. */
	count = atomic_load_acquire(&tcp_fastopen_pending);
	for (;;) {
		if (count >= TCP_FASTOPEN_PENDING_MAX)
			return 0;

		/* Claims one place of the pending count. */
		exchanged = atomic_compare_exchange(&tcp_fastopen_pending, &count, count + 1U);
		if (exchanged)
			break;
	}

	/* Succeeded: a place is taken. */
	return 1;
}

/* Gives back a connection's place among the Fast Open connections waiting for their handshake, if it holds one; under its socket lock. */
static void
tcp_fastopen_pending_give_locked(
	struct tcp_endpoint *endpoint)
{
	/* Only a connection that took one. */
	if (endpoint->tcp.tfo_pending == 0)
		return;

	/* Releases its place. */
	endpoint->tcp.tfo_pending = 0;
	(void)atomic_fetch_add_relaxed(&tcp_fastopen_pending, 0U - 1U);
}

/* Gives the clock in SYN cookie steps (TCP_SYNCOOKIE_STEP_US). */
static uint32_t
tcp_syncookie_count_now(
	void)
{
	uint32_t count;

	/* The TCP clock divided into steps, modulo 2^32. */
	count = (uint32_t)(tcp_now_us64() / TCP_SYNCOOKIE_STEP_US);

	/* Succeeded: the count. */
	return count;
}

/*
 * Gives the window a SYN cookie's SYN-ACK offers, and its child then
 * keeps to: what the listener's buffer would give a child, within the
 * unscaled field of a SYN.  The caller holds the listener's lock.
 */
static uint32_t
tcp_syncookie_window(
	struct tcp_endpoint *listener)
{
	uint32_t window;

	/* The listener's room, which a child starts with, cut to the field. */
	window = tcp_receive_window(listener);
	if (window > 0xffffU)
		window = 0xffffU;

	/* Succeeded: the window. */
	return window;
}

/*
 * Finds how a SYN cookie's SYN-ACK goes back to a SYN's sender: the
 * device (held, or NULL for IPv6 to a peer not on a link-local address)
 * and the segment size this end offers, as tcp_path_mss gives a
 * connection's within the listener's TCP_MAXSEG.
 */
static int
tcp_syncookie_route(
	const struct tcp_segment_addresses *addresses,
	struct tcp_endpoint *listener,
	struct net_device **device,
	uint32_t *mss)
{
	struct net_route route;
	unsigned user_mss;
	int linklocal;
	int error;

	/* Over IPv6: the interface of a link-local peer, else the routing's. */
	*device = NULL;
	user_mss = atomic_load_acquire(&listener->tcp.user_mss);
	if (addresses->family == AF_INET6) {
		linklocal = in6_is_linklocal(&addresses->source6);
		if (linklocal) {
			*device = net_device_find_by_index_ref(addresses->ifindex);
			if (*device == NULL)
				return ENETUNREACH;
		}

		/* The segment size over the route to the peer. */
		*mss = tcp_path_mss_to(*device, 1, 0, &addresses->source6, user_mss);
		return 0;
	}

	/* Over IPv4: the interface the peer is reached through, from the address the SYN came to. */
	error = route_lookup_source_ref(addresses->source, addresses->destination, &route);
	if (error != 0)
		return error;

	/* Hands the device out and gives the route back. */
	*device = route.device;
	route.device = NULL;
	route_release(&route);
	if (*device == NULL)
		return ENETUNREACH;

	/* The segment size over that device. */
	*mss = tcp_path_mss_to(*device, 0, addresses->source, &addresses->source6, user_mss);

	/* Succeeded: the way and the size. */
	return 0;
}

/*
 * Tells what ECN a SYN cookie's SYN-ACK agrees to, as tcp_ecn_passive_syn
 * would for a child, and adds its flags: ECE for RFC 3168's, or Accurate
 * ECN's echo of the SYN's ECN field (RFC 9768 table 2).  Gives 1 when it
 * agrees to either.
 */
static unsigned
tcp_syncookie_ecn(
	const struct tcp_syn_offer *offer,
	uint8_t *flags,
	int *ae)
{
	unsigned mode;
	unsigned bits;
	unsigned field;
	unsigned ace;
	int accurate;

	/* None when net.tcp.ecn says so. */
	mode = tcp_ecn_mode;
	if (mode == TCP_ECN_OFF)
		return 0;

	/* Takes the SYN's ECN bits. */
	bits = offer->ecn & TCP_ACE_MASK;

	/* Accurate ECN where net.tcp.ecn takes it and the SYN asks for it: the SYN's field fed back. */
	accurate = 0;
	if (mode == TCP_ECN_ACCURATE || mode == TCP_ECN_ACCURATE_ACCEPT) {
		if (bits != 0 && bits != (TCP_ACE_CWR | TCP_ACE_ECE))
			accurate = 1;
	}

	/* Accurate ECN answers with the field the SYN carried. */
	if (accurate) {
		field = (offer->ecn >> TCP_ECN_OFFER_FIELD_SHIFT) & PACKET_BUF_ECN_MASK;
		ace = TCP_ACCECN_ACE_NOT_ECT;
		if (field == PACKET_BUF_ECN_ECT1)
			ace = TCP_ACCECN_ACE_ECT1;
		else if (field == PACKET_BUF_ECN_ECT0)
			ace = TCP_ACCECN_ACE_ECT0;
		else if (field == PACKET_BUF_ECN_CE)
			ace = TCP_ACCECN_ACE_CE;

		/* Puts the codepoint into the flags. */
		*flags |= tcp_ace_flags(ace, ae);
		return 1;
	}

	/* RFC 3168's for an ECN-setup SYN. */
	if ((bits & (TCP_ACE_CWR | TCP_ACE_ECE)) == (TCP_ACE_CWR | TCP_ACE_ECE)) {
		*flags |= TCP_ECE;
		return 1;
	}

	/* None asked for. */
	return 0;
}

/*
 * Answers a SYN with a SYN cookie (RFC 4987 section 3.6): a SYN-ACK built
 * and sent here, as tcp_send_reset sends a reset, with no connection kept.
 * Its initial sequence number is the cookie; with timestamps, its TSval
 * carries the window scale, SACK-Permitted and ECN the SYN offered, and
 * without them it offers none of these, so neither end assumes them.
 */
static void
tcp_syncookie_send(
	struct tcp_endpoint *listener,
	const struct tcp_segment_addresses *addresses,
	uint16_t source_port,
	const struct tcp_syn_offer *offer)
{
	struct net_device *device;
	struct packet_buf *packet;
	struct tcp_wire *tcp;
	struct tcp_syncookie_options cookie_options;
	uint8_t tuple[TCP_TUPLE_BYTES];
	const uint8_t *key;
	uint8_t *option;
	size_t tuple_length;
	size_t options;
	size_t at;
	unsigned long irq;
	unsigned index;
	unsigned bits;
	uint32_t peer_mss;
	uint32_t mss;
	uint32_t window;
	uint32_t sequence;
	uint32_t offset;
	uint32_t tsval;
	uint16_t local_port;
	uint16_t checksum;
	uint8_t flags;
	int timestamps;
	int ecn;
	int ae;
	int ipv6;
	int error;

	/* The listener's port and the window a child would offer. */
	irq = spin_lock_irqsave(&listener->tcp.inet.socket.lock);

	local_port = listener->tcp.inet.local_port;
	window = tcp_syncookie_window(listener);

	spin_unlock_irqrestore(&listener->tcp.inet.socket.lock, irq);

	/* The way back and the segment size this end offers. */
	error = tcp_syncookie_route(addresses, listener, &device, &mss);
	if (error != 0)
		return;

	/* The cookie: the size the SYN offered (RFC 9293's default without one), the clock and the four-tuple. */
	ipv6 = addresses->family == AF_INET6;
	peer_mss = offer->mss;
	if (peer_mss == 0)
		peer_mss = ipv6 ? TCP_FASTOPEN_MSS_DEFAULT6 : TCP_FASTOPEN_MSS_DEFAULT;

	/* The cookie names the nearest size the table keeps. */
	index = tcp_syncookie_mss_index(peer_mss);
	tuple_length = tcp_segment_tuple(addresses, local_port, source_port, tuple);
	key = tcp_isn_key();
	sequence = tcp_syncookie_make(key, TCP_ISN_KEY_BYTES, tuple, tuple_length, TCP_TUPLE_HASH_COOKIE,
	    offer->sequence, tcp_syncookie_count_now(), index);

	/* The options it offers: the MSS always; timestamps, SACK-Permitted, the window scale and ECN only with timestamps. */
	timestamps = offer->timestamps && tcp_timestamps_enabled != 0;
	flags = TCP_SYN | TCP_ACK;
	ae = 0;
	ecn = 0;
	options = 4U;
	if (timestamps) {
		ecn = (int)tcp_syncookie_ecn(offer, &flags, &ae);
		options += TCP_TIMESTAMP_BYTES;
		if (offer->sack)
			options += 4U;

		/* Counts the window scale option. */
		if (offer->wscale >= 0)
			options += 4U;
	}

	/* Builds the segment. */
	packet = packet_buf_alloc(PACKET_BUF_DEFAULT_HEADROOM);
	if (packet == NULL) {
		if (device != NULL)
			net_device_release(device);

		/* Without a packet there is nothing to send. */
		return;
	}

	/* Appends the TCP header with its options. */
	tcp = packet_buf_append(packet, sizeof(*tcp) + options);
	if (tcp == NULL) {
		packet_buf_free(packet);
		if (device != NULL)
			net_device_release(device);

		/* Gives up with the packet and the device released. */
		return;
	}

	/* The header: the cookie, the SYN acknowledged, the window unscaled as in any SYN. */
	kern_memset(tcp, 0, sizeof(*tcp) + options);
	wire_put16(tcp->source, local_port);
	wire_put16(tcp->destination, source_port);
	wire_put32(tcp->sequence, sequence);
	wire_put32(tcp->acknowledgement, offer->sequence + 1U);
	tcp->data_offset = (uint8_t)((5U + options / 4U) << 4);
	if (ae)
		tcp->data_offset |= TCP_AE_BIT;

	/* Sets the flags. */
	tcp->flags = flags;
	wire_put16(tcp->window, (uint16_t)window);

	/* The timestamps first, the options in TSval's low bits, the SYN's TSval echoed. */
	option = (uint8_t *)(tcp + 1);
	at = 0;
	if (timestamps) {
		cookie_options.wscale = offer->wscale;
		cookie_options.sack = offer->sack;
		cookie_options.ecn = ecn;
		bits = tcp_syncookie_ts_options(&cookie_options);
		offset = tcp_tuple_bytes_hash(tuple, tuple_length, TCP_TUPLE_HASH_TIMESTAMP);
		tsval = tcp_syncookie_tsval(tcp_now_ms() + offset, bits);
		option[0] = TCP_OPTION_NOP;
		option[1] = TCP_OPTION_NOP;
		option[2] = TCP_OPTION_TIMESTAMP;
		option[3] = TCP_TIMESTAMP_LENGTH;
		wire_put32(option + 4U, tsval);
		wire_put32(option + 8U, offer->timestamp);
		at = TCP_TIMESTAMP_BYTES;
	}

	/* The MSS, then SACK-Permitted and the window scale as tcp_output_segment lays them out. */
	option[at] = TCP_OPTION_MSS;
	option[at + 1U] = 4U;
	option[at + 2U] = (uint8_t)(mss >> 8);
	option[at + 3U] = (uint8_t)(mss & 0xffU);
	at += 4U;
	if (timestamps && offer->sack) {
		option[at] = TCP_OPTION_NOP;
		option[at + 1U] = TCP_OPTION_NOP;
		option[at + 2U] = TCP_OPTION_SACK_PERMITTED;
		option[at + 3U] = 2U;
		at += 4U;
	}

	/* The window scale follows, behind the padding that aligns it, when timestamps lead the options. */
	if (timestamps && offer->wscale >= 0) {
		option[at] = TCP_OPTION_NOP;
		option[at + 1U] = TCP_OPTION_WSCALE;
		option[at + 2U] = 3U;
		option[at + 3U] = TCP_RECEIVE_WSCALE;
	}

	/* The class the listener's packets go with; the SYN-ACK itself is Not-ECT. */
	packet->traffic_class = inet_socket_send_class(&listener->tcp.inet, ipv6);

	/* Counted on the listener, which checks the acknowledgements that match no connection as cookies from now. */
	irq = spin_lock_irqsave(&listener->tcp.inet.socket.lock);

	listener->tcp.counters.syncookies_sent++;
	listener->tcp.syncookie_last_ticks = sched_ticks();
	if (listener->tcp.syncookie_last_ticks == 0)
		listener->tcp.syncookie_last_ticks = 1;

	spin_unlock_irqrestore(&listener->tcp.inet.socket.lock, irq);

	/* Over IPv6, from the address the SYN came to; a SYN-ACK lost is answered again at the next SYN. */
	if (ipv6) {
		checksum = net_checksum_pseudo6(addresses->destination6.s6_addr, addresses->source6.s6_addr, IPPROTO_TCP,
		    packet->data, packet->length);
		wire_put16(tcp->checksum, checksum);
		(void)ipv6_output(device, &addresses->destination6, &addresses->source6, IPPROTO_TCP, 0U, packet);
		if (device != NULL)
			net_device_release(device);

		/* The answer went over IPv6; nothing more to do. */
		return;
	}

	/* Over IPv4 likewise. */
	checksum = net_checksum_pseudo(addresses->destination, addresses->source, IPPROTO_TCP,
	    packet->data, packet->length);
	wire_put16(tcp->checksum, checksum);
	(void)ipv4_output_from(device, addresses->source, IPPROTO_TCP, addresses->destination, packet);
	net_device_release(device);
}

/*
 * Takes an acknowledgement that matched no connection at a listener as
 * the answer to a SYN cookie.  One that checks makes the child as
 * tcp_passive_syn would, in SYN_RECEIVED with the cookie's SYN-ACK as
 * sent, and goes to it to complete the handshake (*packet is then NULL);
 * one whose accept queue is full is dropped, the peer sending it again.
 * Reports whether the segment was taken; one that was not is answered
 * with a reset.
 */
static int
tcp_syncookie_ack(
	struct tcp_endpoint *listener,
	const struct tcp_segment_addresses *addresses,
	const struct tcp_wire *segment,
	size_t header_length,
	struct packet_buf **packet,
	unsigned ace)
{
	struct socket *created;
	struct tcp_endpoint *child;
	struct net_device *device;
	struct tcp_syn_offer offer;
	struct tcp_syncookie_options cookie_options;
	uint8_t tuple[TCP_TUPLE_BYTES];
	const uint8_t *key;
	size_t tuple_length;
	unsigned long irq;
	unsigned mode;
	unsigned ecn_mode;
	unsigned index;
	uint64_t now;
	uint64_t last;
	uint64_t life;
	uint32_t sequence;
	uint32_t acknowledgement;
	uint32_t timestamp;
	uint32_t echo;
	uint32_t mss;
	uint32_t window;
	uint16_t local_port;
	uint16_t source_port;
	int timestamped;
	int listening;
	int full;
	int valid;
	int error;

	/* Only under net.tcp.syncookies, and never a SYN or a reset. */
	mode = tcp_syncookies_mode;
	if (mode == TCP_SYNCOOKIES_OFF || (segment->flags & (TCP_SYN | TCP_RST)) != 0)
		return 0;

	/* Whether the listener still listens, its port, and when its last cookie went. */
	irq = spin_lock_irqsave(&listener->tcp.inet.socket.lock);

	listening = listener->tcp.state == TCP_LISTEN;
	local_port = listener->tcp.inet.local_port;
	last = listener->tcp.syncookie_last_ticks;

	spin_unlock_irqrestore(&listener->tcp.inet.socket.lock, irq);

	/* A listener that sent no cookie within a cookie's life takes none (but always under 2). */
	if (!listening)
		return 0;

	/* A cookie was sent within its life, or the mode is always. */
	now = sched_ticks();
	life = kern_ms_to_ticks(TCP_SYNCOOKIE_STEP_US * TCP_SYNCOOKIE_AGE / 1000U);
	if (mode != TCP_SYNCOOKIES_ALWAYS && (last == 0 || now - last > life))
		return 0;

	/* The cookie is the acknowledgement less one, made for the peer's initial number, the sequence less one. */
	sequence = wire_get32(segment->sequence);
	acknowledgement = wire_get32(segment->acknowledgement);
	source_port = wire_get16(segment->source);
	tuple_length = tcp_segment_tuple(addresses, local_port, source_port, tuple);
	key = tcp_isn_key();
	index = 0;
	valid = tcp_syncookie_check(key, TCP_ISN_KEY_BYTES, tuple, tuple_length, TCP_TUPLE_HASH_COOKIE,
	    sequence - 1U, tcp_syncookie_count_now(), acknowledgement - 1U, &index);
	if (!valid) {
		irq = spin_lock_irqsave(&listener->tcp.inet.socket.lock);

		listener->tcp.counters.syncookies_refused++;

		spin_unlock_irqrestore(&listener->tcp.inet.socket.lock, irq);
		return 0;
	}

	/* The options the cookie's TSval kept, when the acknowledgement echoes it. */
	timestamp = 0;
	echo = 0;
	timestamped = tcp_timestamp_option(segment, header_length, &timestamp, &echo);
	cookie_options.wscale = -1;
	cookie_options.sack = 0;
	cookie_options.ecn = 0;
	if (timestamped && tcp_timestamps_enabled != 0)
		tcp_syncookie_ts_decode(echo, &cookie_options);

	/* What the SYN offered, as far as the cookie kept it. */
	kern_memset(&offer, 0, sizeof(offer));
	offer.sequence = sequence - 1U;
	offer.mss = tcp_syncookie_mss(index);
	offer.wscale = cookie_options.wscale;
	offer.sack = cookie_options.sack;
	offer.timestamps = timestamped && tcp_timestamps_enabled != 0;
	offer.timestamp = timestamp;

	/* The segment size the SYN-ACK offered, found again the same way. */
	error = tcp_syncookie_route(addresses, listener, &device, &mss);
	if (device != NULL)
		net_device_release(device);

	/* A SYN with no usable route gets no child. */
	if (error != 0)
		return 0;

	/* Creates the child socket, of the listener's family. */
	error = socket_create(listener->tcp.inet.family, SOCK_STREAM, IPPROTO_TCP, &created);
	if (error != 0) {
		packet_buf_free(*packet);
		*packet = NULL;
		return 1;
	}

	/* The new socket's endpoint is the child connection. */
	child = tcp_endpoint(created);

	/* A full accept queue drops it (as Linux does), and a listener gone takes nothing. */
	irq = spin_lock_irqsave(&listener->tcp.inet.socket.lock);

	full = listener->tcp.accept_count >= listener->tcp.listen_backlog;
	if (listener->tcp.state != TCP_LISTEN || full) {
		if (full)
			listener->tcp.counters.syncookies_refused++;

		/* Releases the lock, the socket and the packet. */
		spin_unlock_irqrestore(&listener->tcp.inet.socket.lock, irq);
		socket_release(created);
		packet_buf_free(*packet);
		*packet = NULL;
		return 1;
	}

	/* The child takes what the SYN offered and what the listener passes on. */
	tcp_child_inherit_locked(child, listener, addresses, source_port, &offer);

	/* Its sequence space starts at the cookie, the SYN-ACK sent and nothing kept of it. */
	child->tcp.send_unacknowledged = acknowledgement - 1U;
	child->tcp.send_next = acknowledgement;
	child->tcp.send_max = acknowledgement;

	/*
	 * ECN as the SYN-ACK agreed (RFC 9768 section 5.1): Accurate ECN when
	 * the acknowledgement's ACE is 2 to 7 and net.tcp.ecn takes it, which
	 * only an Accurate ECN client sends; RFC 3168's otherwise.
	 */
	ecn_mode = tcp_ecn_mode;
	if (cookie_options.ecn && ace >= TCP_ACCECN_ACE_NOT_ECT &&
	    (ecn_mode == TCP_ECN_ACCURATE || ecn_mode == TCP_ECN_ACCURATE_ACCEPT)) {
		tcp_ecn_accurate_start_locked(child);
		child->tcp.ecn_ect = 1;
		child->tcp.ecn_respond = 1;
	} else if (cookie_options.ecn && ecn_mode != TCP_ECN_OFF) {
		child->tcp.ecn_on = TCP_ECN_STATE_CLASSIC;
		child->tcp.ecn_ect = 1;
		child->tcp.ecn_respond = 1;
	}

	/* The segment size and the window the SYN-ACK offered, which the child keeps to. */
	window = tcp_syncookie_window(listener);
	child->tcp.receive_mss = mss;
	child->tcp.advertised_window = window;
	child->tcp.receive_edge = child->tcp.receive_next + window;
	child->tcp.receive_edge_set = 1;

	child->tcp.queue_next = listener->tcp.half_open_head;
	listener->tcp.half_open_head = &child->tcp;
	listener->tcp.half_open_count++;
	listener->tcp.counters.syncookies_accepted++;

	spin_unlock_irqrestore(&listener->tcp.inet.socket.lock, irq);

	/* Half-open, its SYN-ACK acknowledged by the segment now taken. */
	irq = spin_lock_irqsave(&child->tcp.inet.socket.lock);

	child->tcp.state = TCP_SYN_RECEIVED;

	spin_unlock_irqrestore(&child->tcp.inet.socket.lock, irq);

	/* The segment goes to the child, which the lookup now finds, and completes its handshake. */
	(void)tcp_segment_input(*packet, addresses);
	*packet = NULL;

	/* Succeeded: the segment was taken. */
	return 1;
}

/*
 * Gives a listener's child its addresses: the segment's peer, and the
 * listener's address or, on a wildcard, the one the segment came to.  An
 * IPv4 segment to an IPv6 listener makes an IPv4-mapped child.
 */
static void
tcp_child_addresses(
	struct tcp_endpoint *child,
	const struct tcp_endpoint *listener,
	const struct tcp_segment_addresses *addresses)
{
	int unspecified;
	int linklocal;

	/* An IPv4 connection: the listener's address, or the segment's. */
	child->tcp.inet.v6only = listener->tcp.inet.v6only;
	if (addresses->family == AF_INET) {
		if (listener->tcp.inet.local_address == 0)
			child->tcp.inet.local_address = addresses->destination;
		else
			child->tcp.inet.local_address = listener->tcp.inet.local_address;
		child->tcp.inet.remote_address = addresses->source;
		if (child->tcp.inet.family == AF_INET6)
			child->tcp.inet.mapped = 1;
		return;
	}

	/* An IPv6 one: the same, with the interface a link-local peer is on. */
	unspecified = in6_is_unspecified(&listener->tcp.inet.local6);
	if (unspecified)
		child->tcp.inet.local6 = addresses->destination6;
	else
		child->tcp.inet.local6 = listener->tcp.inet.local6;
	child->tcp.inet.remote6 = addresses->source6;
	linklocal = in6_is_linklocal(&addresses->source6);
	if (linklocal)
		child->tcp.inet.scope6 = addresses->ifindex;
}

/*
 * Tells whether a segment's acknowledgement is acceptable to a connection
 * in SYN_SENT, under the socket lock: the segment carries none, or it
 * acknowledges the SYN this end sent, ISS < SEG.ACK =< SND.NXT (RFC 9293
 * section 3.10.7.3).  send_unacknowledged is still the initial sequence
 * number there.
 */
static int
tcp_syn_sent_acceptable_locked(
	const struct tcp_endpoint *endpoint,
	uint8_t flags,
	uint32_t acknowledgement)
{
	uint32_t sent_end;
	int after_initial;
	int beyond_sent;

	/* A segment that acknowledges nothing is judged by its other bits. */
	if ((flags & TCP_ACK) == 0)
		return 1;

	/* One at or before the initial sequence number acknowledges nothing this end sent. */
	after_initial = tcp_sequence_before(endpoint->tcp.send_unacknowledged, acknowledgement);
	if (!after_initial)
		return 0;

	/* One past what was handed to the device acknowledges what was never sent. */
	sent_end = tcp_sent_end_locked(endpoint);
	beyond_sent = tcp_sequence_before(sent_end, acknowledgement);
	if (beyond_sent)
		return 0;

	/* Succeeded: it acknowledges the SYN. */
	return 1;
}

/*
 * Tells what error a reset reports to the socket, under the socket lock.
 *
 * A connection that is still sending its SYN has not been accepted by
 * anyone, so a reset there means the peer refused it: connect(2) reports
 * ECONNREFUSED.  RFC 793 accepts such a reset only when it acknowledges the
 * SYN, so a stray one cannot end the attempt; 0 means "ignore it".  A reset
 * in any other state resets a connection that existed.
 */
static int
tcp_reset_error_locked(
	const struct tcp_endpoint *endpoint,
	uint8_t flags,
	uint32_t acknowledgement)
{
	/* A connection past the handshake is reset. */
	if (endpoint->tcp.state != TCP_SYN_SENT)
		return ECONNRESET;

	/* A reset that acknowledges nothing does not answer the SYN. */
	if ((flags & TCP_ACK) == 0)
		return 0;

	/* A reset for another sequence space answers some other SYN. */
	if (acknowledgement != endpoint->tcp.send_next)
		return 0;

	/* Succeeded: the peer refused this connection. */
	return ECONNREFUSED;
}

/* Takes an IPv4 TCP segment whose checksum holds. */
static int
tcp_input(
	struct packet_buf *packet,
	uint32_t source,
	uint32_t destination)
{
	struct tcp_segment_addresses addresses;
	uint16_t checksum;
	int error;

	/* Drops a short or corrupt segment. */
	if (packet == NULL || packet->length < sizeof(struct tcp_wire)) {
		packet_buf_free(packet);
		return EINVAL;
	}

	/* Checks the checksum, unless the device found it right. */
	checksum = 0;
	if ((packet->flags & PACKET_BUF_RX_CSUM_L4) == 0)
		checksum = net_checksum_pseudo(source, destination, IPPROTO_TCP, packet->data, packet->length);
	if (checksum != 0) {
		packet_buf_free(packet);
		return EINVAL;
	}

	/* Hands it on with its addresses. */
	kern_memset(&addresses, 0, sizeof(addresses));
	addresses.family = AF_INET;
	addresses.source = source;
	addresses.destination = destination;
	error = tcp_segment_input(packet, &addresses);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Takes a packet GRO merged apart and hands each segment on in order, as
 * they came: the head with its own payload, then each merged one with its
 * own TCP header put back in front of its payload (GRO left it in place,
 * and it is as long as the head's).  Reports the first segment's failure.
 */
static int
tcp_gro_split_input(
	struct packet_buf *packet,
	const struct tcp_segment_addresses *addresses)
{
	const struct tcp_wire *tcp;
	struct packet_buf *segment;
	struct packet_buf *following;
	size_t header_length;
	void *pushed;
	int first_error;
	int error;

	/* The head goes first, alone. */
	tcp = (const struct tcp_wire *)packet->data;
	header_length = (size_t)(tcp->data_offset >> 4) * 4U;
	following = packet->gro_next;
	packet->gro_next = NULL;
	packet->gro_segs = 0;
	first_error = tcp_segment_input(packet, addresses);

	/* Then each merged segment, its header back on. */
	while (following != NULL) {
		segment = following;
		following = segment->gro_next;
		segment->gro_next = NULL;
		pushed = packet_buf_push(segment, header_length);
		if (pushed == NULL) {
			packet_buf_free(segment);
			continue;
		}

		/* Delivers the segment as if it came alone, and keeps the first error. */
		error = tcp_segment_input(segment, addresses);
		if (first_error == 0)
			first_error = error;
	}

	/* Reports what the first failing segment met. */
	if (first_error != 0)
		return first_error;

	/* Succeeded: every segment taken. */
	return 0;
}

/*
 * Queues a merged packet's payloads for the reader in order, each as its
 * own packet (the head already at its payload, the others left there by
 * GRO), each moving receive_next as it is queued.  Those after a payload
 * the queue refused are refused too, since queued they would leave a gap
 * in the stream, and freed.  bytes says how many bytes were queued and
 * refused how many segments were not; the head's result is reported.
 */
static int
tcp_enqueue_merged(
	struct tcp_endpoint *endpoint,
	struct packet_buf *packet,
	size_t *bytes,
	unsigned *refused)
{
	struct packet_buf *segment;
	struct packet_buf *following;
	size_t length;
	int head_error;
	int error;

	/* The head first, detached from the others. */
	following = packet->gro_next;
	packet->gro_next = NULL;
	packet->gro_segs = 0;
	length = packet->length;
	*bytes = 0;
	*refused = 0;
	head_error = socket_enqueue_stream_advance(&endpoint->tcp.inet.socket, packet, &endpoint->tcp.receive_next);
	error = head_error;
	if (error == 0)
		*bytes += length;
	else
		*refused += 1U;

	/* Then each one after it while the queue takes them. */
	while (following != NULL) {
		segment = following;
		following = segment->gro_next;
		segment->gro_next = NULL;
		if (error != 0) {
			packet_buf_free(segment);
			*refused += 1U;
			continue;
		}

		/* Queues the payload on the receive stream and counts the bytes taken. */
		length = segment->length;
		error = socket_enqueue_stream_advance(&endpoint->tcp.inet.socket, segment, &endpoint->tcp.receive_next);
		if (error == 0)
			*bytes += length;
		else
			*refused += 1U;
	}

	/* The head refused: nothing was queued. */
	if (head_error != 0)
		return head_error;

	/* Succeeded: the head queued, and the others as bytes and refused say. */
	return 0;
}

/* Takes an IPv6 TCP segment whose checksum holds. */
static int
tcp6_input(
	struct packet_buf *packet,
	const struct in6_addr *source,
	const struct in6_addr *destination)
{
	struct tcp_segment_addresses addresses;
	uint16_t checksum;
	int multicast;
	int error;

	/* Drops a short or corrupt segment, and one to a group. */
	if (packet == NULL || packet->length < sizeof(struct tcp_wire)) {
		packet_buf_free(packet);
		return EINVAL;
	}

	/* Checks the checksum, unless the device found it right. */
	checksum = 0;
	if ((packet->flags & PACKET_BUF_RX_CSUM_L4) == 0) {
		checksum = net_checksum_pseudo6(source->s6_addr, destination->s6_addr, IPPROTO_TCP, packet->data,
		    packet->length);
	}

	/* Drops a corrupt one. */
	if (checksum != 0) {
		packet_buf_free(packet);
		return EINVAL;
	}

	multicast = in6_is_multicast(destination);
	if (multicast) {
		packet_buf_free(packet);
		return EINVAL;
	}

	/* Hands it on with its addresses and the interface it came in on. */
	kern_memset(&addresses, 0, sizeof(addresses));
	addresses.family = AF_INET6;
	addresses.source6 = *source;
	addresses.destination6 = *destination;
	if (packet->device != NULL)
		addresses.ifindex = packet->device->ifindex;
	error = tcp_segment_input(packet, &addresses);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Handles an incoming TCP segment of either family, its checksum checked. */
static int
tcp_segment_input(
	struct packet_buf *packet,
	const struct tcp_segment_addresses *addresses)
{
	const struct tcp_wire *tcp;
	struct tcp_endpoint *endpoint;
	uint32_t sequence;
	uint32_t acknowledgement;
	uint16_t source_port;
	uint16_t destination_port;
	size_t header_length;
	size_t payload_length;
	size_t head_payload;
	uint8_t flags;
	uint8_t note_flags;
	enum tcp_state state;
	unsigned long socket_irq;
	struct tcp_discard retransmit;
	int reset_error;
	enum tcp_reset_check reset_check;
	uint32_t resend_sequence;
	int resend;
	int established;
	uint32_t sent_end;
	unsigned sent;
	unsigned slot;
	int old_payload;
	int accept_payload;
	int discard_payload;
	int queued;
	int advanced;
	int enqueue_error;
	int window_opened;
	int duplicate;
	int counted;
	int sack_new;
	int dsack;
	int dsack_any;
	int sack_lost;
	int oldest_lost;
	struct tcp_pending *oldest;
	int limited_wake;
	int frto_output;
	int eifel_output;
	int timestamped;
	int paws;
	uint32_t timestamp;
	uint32_t timestamp_echo;
	uint32_t dsack_end;
	uint32_t previous_sacked;
	uint32_t delivered;
	int sack_resend;
	int moved;
	int fast;
	int reprobe;
	uint32_t previous_unacknowledged;
	int window_update;
	int acknowledges_unsent;
	int acknowledges_old;
	uint32_t overlap;
	int starts_before;
	uint32_t segment_window;
	uint32_t previous_window;
	int offered_wscale;
	int offered_sack;
	int within_max;
	int rewound_part;
	int resend_part;
	uint32_t segment_size;
	uint32_t pieces;
	int before;
	int retired;
	int wake;
	int accept_fin;
	int gap_filled;
	int abort_payload;
	int after_fin;
	int reopen;
	int release;
	int acceptable;
	int fin_acknowledged;
	int error;
	uint64_t now;
	struct packet_buf *eof;
	void *pulled;
	unsigned ace;
	struct tcp_syn_offer offer;
	int taken;
	int repeated;
	int carries;
	int syn_only;
	int tfo_sent;
	int tfo_data_sent;
	int tfo_present;
	uint8_t tfo_cookie[TCP_FASTOPEN_MAX_COOKIE_LEN];
	uint8_t tfo_cookie_length;
	unsigned accecn_have;
	uint32_t accecn_fields[3];
	uint32_t ecn_delivered;
	uint64_t prior_delivered_total;
	int has_sack;
	int ecn_ack_now;
	struct packet_buf *merged;
	unsigned segments;
	unsigned refused_segments;
	uint32_t window_sequence;
	size_t last_payload;
	size_t queued_bytes;
	int whole;
	unsigned orphaned;
	struct tcp_input_facts facts;
#if CONFIG_TCP_TEST_LOSS
	int dropped;
#endif

	/* Drops a segment whose header does not fit. */
	tcp = (const struct tcp_wire *)packet->data;
	header_length = (size_t)(tcp->data_offset >> 4) * 4U;
	if (header_length < sizeof(*tcp) || header_length > packet->length) {
		packet_buf_free(packet);
		return EINVAL;
	}

	/* Finds the connection or listener; an unmatched segment is dropped. */
	source_port = wire_get16(tcp->source);
	destination_port = wire_get16(tcp->destination);
	endpoint = tcp_lookup(addresses, source_port, destination_port);
	if (endpoint == NULL && packet->gro_next != NULL) {
		/* A merged packet is answered segment by segment, as they came. */
		error = tcp_gro_split_input(packet, addresses);
		if (error != 0)
			return error;

		/* Succeeded: each segment answered. */
		return 0;
	}

	if (endpoint == NULL) {
		tcp_send_reset(addresses, tcp, packet->length - header_length);
		packet_buf_free(packet);
		return 0;
	}

	sequence = wire_get32(tcp->sequence);
	acknowledgement = wire_get32(tcp->acknowledgement);
	flags = tcp->flags;
	payload_length = packet->length - header_length;
	head_payload = payload_length;

	/*
	 * A packet GRO merged (ipv4.c) stands for its segments: one sequence
	 * range of all their payloads under the head's header, which the
	 * others repeat but for the sequence number and a PSH on the last
	 * (which this input does not read).  window_sequence is the last
	 * segment's, the one the window update of each segment in turn would
	 * have recorded last.
	 */
	segments = 1;
	window_sequence = sequence;
	last_payload = payload_length;
	merged = packet->gro_next;
	while (merged != NULL) {
		segments++;
		window_sequence += (uint32_t)last_payload;
		last_payload = merged->length;
		payload_length += merged->length;
		merged = merged->gro_next;
	}

	/* The timestamps the segment carries (RFC 7323), if any. */
	timestamp = 0;
	timestamp_echo = 0;
	timestamped = tcp_timestamp_option(tcp, header_length, &timestamp, &timestamp_echo);

	/*
	 * Its ECN flags as ACE's three bits (AE, CWR, ECE: RFC 9768 section
	 * 3.2.2), and its Accurate ECN option and whether it has SACK blocks.
	 */
	ace = 0;
	if ((tcp->data_offset & TCP_AE_BIT) != 0)
		ace |= TCP_ACE_AE;

	/* CWR is part of the counter. */
	if ((flags & TCP_CWR) != 0)
		ace |= TCP_ACE_CWR;

	/* ECE is part of the counter. */
	if ((flags & TCP_ECE) != 0)
		ace |= TCP_ACE_ECE;

	/* Starts with no option fields and no SACK blocks. */
	accecn_fields[0] = 0;
	accecn_fields[1] = 0;
	accecn_fields[2] = 0;
	has_sack = 0;
	accecn_have = tcp_accecn_option(tcp, header_length, accecn_fields, &has_sack);
	ecn_ack_now = 0;

	/*
	 * The state, and whether a merged packet is taken whole: only by an
	 * established connection, and only when it starts at receive_next
	 * (which nothing but this worker moves), so that it is all new data
	 * in order.  Anything else (a handshake, a closing connection, a
	 * segment out of order, repeated or overlapping) goes segment by
	 * segment, which reorders, trims, reports duplicates and acknowledges
	 * each as it came.  net.tcpstats counts the segments merged onto
	 * another either way.
	 */
	if (segments == 1U) {
		state = __atomic_load_n(&endpoint->tcp.state, __ATOMIC_RELAXED);
		whole = 0;
	} else {
		socket_irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

		state = endpoint->tcp.state;
		whole = 0;
		if (state == TCP_ESTABLISHED &&
		    sequence == endpoint->tcp.receive_next)
			whole = 1;
		endpoint->tcp.counters.gro_merges += segments - 1U;

		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);
	}

#if CONFIG_TCP_TEST_LOSS
	/* A test kernel's loss rule sees each segment. */
	whole = 0;
#endif

	/* A merged packet not taken whole goes as its segments, each looked up again. */
	if (segments > 1 && !whole) {
		socket_release(&endpoint->tcp.inet.socket);
		error = tcp_gro_split_input(packet, addresses);
		if (error != 0)
			return error;

		/* Succeeded: each segment taken as it came. */
		return 0;
	}

#if CONFIG_TCP_TEST_LOSS
	/* A test kernel loses the acknowledgements its loss rule names before TCP sees them. */
	dropped = tcp_test_loss_in(source_port, flags, payload_length);
	if (dropped) {
		packet_buf_free(packet);
		socket_release(&endpoint->tcp.inet.socket);
		return 0;
	}
#endif

	/*
	 * Most segments of a transfer to this end are the next data in order
	 * with nothing else to decide: those are taken here, under one hold
	 * of the lock.  Any other goes the long way below, unchanged.
	 */
	now = 0;
	if (state == TCP_ESTABLISHED) {
		now = sched_ticks();
		facts.sequence = sequence;
		facts.acknowledgement = acknowledgement;
		facts.window_sequence = window_sequence;
		facts.flags = flags;
		facts.header_length = header_length;
		facts.payload_length = payload_length;
		facts.head_payload = head_payload;
		facts.segments = segments;
		facts.timestamped = timestamped;
		facts.timestamp = timestamp;
		facts.now = now;
		taken = tcp_input_fast(endpoint, packet, tcp, &facts);
		if (taken) {
			socket_release(&endpoint->tcp.inet.socket);
			return 0;
		}
	}

	/*
	 * A listener answers a bare SYN with a half-open child, and an
	 * acknowledging segment with a reset (RFC 793 section 3.9, LISTEN): no
	 * connection on the port matched it, so it belongs to one this end has
	 * freed.  The peer of an accepted connection that was closed first sends
	 * its own FIN here once that connection is gone; dropped, the FIN would
	 * be sent again until the peer's close gave up waiting for it.
	 */
	if (state == TCP_LISTEN) {
		if ((flags & (TCP_SYN | TCP_ACK | TCP_RST)) == TCP_SYN) {
			/* What the SYN offers, its Fast Open cookie and data among it. */
			kern_memset(&offer, 0, sizeof(offer));
			offer.sequence = sequence;
			offer.mss = tcp_syn_offered_mss(tcp, header_length);
			offer.wscale = tcp_syn_offered_wscale(tcp, header_length);
			offer.sack = tcp_syn_offered_sack(tcp, header_length);
			offer.timestamps = timestamped;
			offer.timestamp = timestamp;
			offer.ecn = ace | ((unsigned)packet->ecn << TCP_ECN_OFFER_FIELD_SHIFT);
			offer.fastopen = tcp_fastopen_option(tcp, header_length, offer.cookie, &offer.cookie_length);
			offer.header_length = header_length;
			offer.data_length = payload_length;
			(void)tcp_passive_syn(endpoint, addresses, source_port, &offer, &packet);
		} else if ((flags & (TCP_ACK | TCP_RST)) == TCP_ACK) {
			/* An acknowledgement may answer a SYN cookie, which makes its connection now; else a reset. */
			taken = tcp_syncookie_ack(endpoint, addresses, tcp, header_length, &packet, ace);
			if (!taken)
				tcp_send_reset(addresses, tcp, payload_length);
		}

		packet_buf_free(packet);
		socket_release(&endpoint->tcp.inet.socket);
		return 0;
	}

	/* A reset closes the connection and fails any pending connect. */
	if (flags & TCP_RST) {
		tcp_discard_init(&retransmit);
		socket_irq = spin_lock_irqsave(
		    &endpoint->tcp.inet.socket.lock);

		/* Tells a refused connect from a reset connection. */
		reset_error = tcp_reset_error_locked(endpoint, flags,
		    acknowledgement);

		/*
		 * Past the SYN, a reset is taken only at the next sequence
		 * number expected; one elsewhere in the window is challenged,
		 * and one outside it ignored (RFC 5961 section 3.2).
		 */
		reset_check = TCP_RESET_ACCEPT;
		if (endpoint->tcp.state != TCP_SYN_SENT)
			reset_check = tcp_reset_check_locked(endpoint, sequence);
		if (reset_check == TCP_RESET_IGNORE)
			reset_error = 0;

		/* Answers a reset within the window with an acknowledgement, and the connection stays. */
		if (reset_check == TCP_RESET_CHALLENGE) {
			spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock,
			    socket_irq);
			(void)tcp_send_ack(endpoint, 0);
			packet_buf_free(packet);
			socket_release(&endpoint->tcp.inet.socket);
			return 0;
		}

		/* Ignores a reset that does not answer this connection's SYN, or lies outside the window. */
		if (reset_error == 0) {
			spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock,
			    socket_irq);
			packet_buf_free(packet);
			socket_release(&endpoint->tcp.inet.socket);
			return 0;
		}

		tcp_retransmit_reset(endpoint, &retransmit);
		endpoint->tcp.state = TCP_CLOSED;
		endpoint->tcp.active_connect_generation = 0;
		endpoint->tcp.connect_wait_deadline = 0;
		tcp_forget_peer(endpoint);

		/*
		 * A connection that was reset sends no more: after the error is
		 * told, a write is EPIPE (the BSD stacks' socantsendmore), not
		 * ENOTCONN as for a socket never connected.
		 */
		if (reset_error == ECONNRESET)
			endpoint->tcp.inet.socket.write_shutdown = 1;
		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);
		tcp_discard_free(&retransmit);
		tcp_orphan_release(endpoint);
		socket_set_error(&endpoint->tcp.inet.socket, reset_error);
		if (endpoint->tcp.listener != NULL) {
			tcp_listener_remove(endpoint);
			packet_buf_free(packet);
			/* Drop the listener queue and lookup references. */
			socket_release(&endpoint->tcp.inet.socket);
			socket_release(&endpoint->tcp.inet.socket);
			return 0;
		}

		socket_wake_connect(&endpoint->tcp.inet.socket);
		packet_buf_free(packet);
		socket_release(&endpoint->tcp.inet.socket);
		return 0;
	}

	/* Reads the tick clock once for non-established segments that reach here. */
	if (state != TCP_ESTABLISHED)
		now = sched_ticks();

	/* A half-open child completes on the handshake ACK, or repeats its SYN-ACK. */
	if (state == TCP_SYN_RECEIVED) {
		tcp_discard_init(&retransmit);
		resend_sequence = 0;
		resend = 0;
		established = 0;
		carries = 0;
		socket_irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);
		repeated = (flags & (TCP_SYN | TCP_ACK | TCP_RST)) == TCP_SYN && sequence + 1U == endpoint->tcp.receive_next;
		if ((flags & (TCP_SYN | TCP_ACK | TCP_RST)) == TCP_SYN && endpoint->tcp.tfo_syn_data != 0) {
			before = tcp_sequence_before(sequence, endpoint->tcp.receive_next);
			if (before)
				repeated = 1;
		}

		/* A SYN seen before is a resend of the peer's, and is answered again. */
		if (repeated) {
			resend = 1;

			/*
			 * The SYN-ACK is the oldest thing outstanding on a
			 * half-open connection, so that is what a repeated
			 * SYN asks to have sent again.
			 */
			resend_sequence = endpoint->tcp.send_count != 0
			    ? endpoint->tcp.send_queue[
				  endpoint->tcp.send_first].sequence
			    : endpoint->tcp.send_next;

			/*
			 * The SYN-ACK sent again is a resend: no sample from
			 * its handshake, and the data starts with three seconds.
			 * It goes without ECN, so this end marks none of its data
			 * (RFC 9768 section 3.1.5).
			 */
			endpoint->tcp.syn_timed_out = 1;
			endpoint->tcp.ecn_ect = 0;
		}

		/*
		 * The handshake's ACK establishes the connection and gives the
		 * peer's first window, which later segments update by SND.WL1
		 * and SND.WL2 (RFC 9293 section 3.10.7.3).
		 */
		if ((flags & TCP_ACK) != 0 &&
		    acknowledgement == endpoint->tcp.send_next) {
			/*
			 * ECN: the ACK's own field, and under Accurate ECN a pure
			 * one's ACE says how the SYN-ACK came (RFC 9768 section
			 * 3.2.2.1).  One with data or a FIN goes on below as any
			 * segment of the connection, which takes its field there.
			 */
			carries = payload_length != 0 || (flags & TCP_FIN) != 0;
			if (!carries) {
				(void)tcp_ecn_receive_locked(endpoint, packet->ecn, flags, payload_length, 1);
				if (!has_sack)
					tcp_ecn_handshake_ack_locked(endpoint, ace);
			}

			/* The handshake completes: takes its round trip, the peer's acknowledgement and window. */
			tcp_rtt_handshake_locked(endpoint, acknowledgement);
			endpoint->tcp.send_unacknowledged = acknowledgement;
			tcp_retransmit_reset(endpoint, &retransmit);
			endpoint->tcp.peer_window = tcp_segment_window_locked(endpoint, tcp);
			endpoint->tcp.send_window_sequence = sequence;
			endpoint->tcp.send_window_acknowledgement = acknowledgement;
			endpoint->tcp.state = TCP_ESTABLISHED;
			endpoint->tcp.last_receive = now;
			tcp_keepalive_arm_locked(endpoint, now);
			established = 1;

			/* A Fast Open child's handshake ends: its place among the pending ones goes back. */
			tcp_fastopen_pending_give_locked(endpoint);
		}

		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);
		tcp_discard_free(&retransmit);
		if (resend)
			(void)tcp_send_segment_at(endpoint, resend_sequence,
			    TCP_SYN | TCP_ACK, NULL, 0);
		if (established) {
			tcp_start_sending(endpoint, endpoint->tcp.peer_mss);
			socket_wake_send(&endpoint->tcp.inet.socket);
			tcp_listener_established(endpoint);
		}

		/*
		 * The handshake's ACK with data or a FIN (a client's first
		 * write, or a SYN cookie's acknowledgement carrying it) goes on
		 * as a segment of the connection now established, rather than
		 * being dropped for the peer to send again.
		 */
		if (!established || !carries) {
			packet_buf_free(packet);
			socket_release(&endpoint->tcp.inet.socket);
			return 0;
		}

		/* The acknowledgement completes the handshake, so the connection is established. */
		state = TCP_ESTABLISHED;
	}

	/* An active connect completes on the SYN-ACK for its sequence. */
	if (state == TCP_SYN_SENT) {
		tcp_discard_init(&retransmit);
		established = 0;

		/*
		 * A segment that acknowledges what this end did not send belongs
		 * to another connection of the four-tuple, an old one the peer
		 * still holds: a reset at the sequence number it acknowledged
		 * tells the peer to drop that one, and this attempt goes on, its
		 * SYN sent again by the timer (RFC 9293 section 3.10.7.3).
		 */
		socket_irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

		acceptable = tcp_syn_sent_acceptable_locked(endpoint, flags, acknowledgement);

		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);

		if (!acceptable) {
			tcp_send_reset(addresses, tcp, payload_length);
			packet_buf_free(packet);
			socket_release(&endpoint->tcp.inet.socket);
			return 0;
		}

		/*
		 * Timestamps are on when the SYN-ACK carries them too (RFC 7323
		 * section 3.2), its TSval the first to echo; before the segment
		 * size is set, which leaves room for them.
		 */
		if ((flags & (TCP_SYN | TCP_ACK)) == (TCP_SYN | TCP_ACK) && timestamped) {
			socket_irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

			if (endpoint->tcp.ts_offered != 0) {
				endpoint->tcp.ts_on = 1;
				endpoint->tcp.ts_recent = timestamp;
				endpoint->tcp.ts_recent_ticks = now;
			}

			spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);
		}

		/*
		 * The segment size and the congestion window, from the SYN-ACK's
		 * offer and the route, are in place before the writers the
		 * connection's establishment wakes below can send.
		 */
		if ((flags & (TCP_SYN | TCP_ACK)) == (TCP_SYN | TCP_ACK))
			tcp_start_sending(endpoint, tcp_syn_offered_mss(tcp, header_length));
		socket_irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

		/*
		 * Fast Open: a SYN-ACK may acknowledge the SYN without the data
		 * it carried (the server took none), which then goes again at
		 * once as the connection's first segment (RFC 7413 section
		 * 4.2.2, FreeBSD's tfo_partial_ack).
		 */
		syn_only = endpoint->tcp.tfo_syn_data != 0 && endpoint->tcp.send_count != 0 &&
		    acknowledgement == endpoint->tcp.send_unacknowledged + 1U;
		tfo_sent = endpoint->tcp.tfo_option != 0;
		tfo_data_sent = endpoint->tcp.tfo_syn_data != 0;
		if ((flags & (TCP_SYN | TCP_ACK)) == (TCP_SYN | TCP_ACK) &&
		    endpoint->tcp.active_connect_generation != 0 &&
		    (acknowledgement == endpoint->tcp.send_next || syn_only)) {
			/*
			 * ECN as the SYN-ACK answers, before the handshake forgets that the SYN was resent.
			 * The window is set already (tcp_start_sending) but SACK not yet, so a cut here starts no PRR.
			 */
			tcp_ecn_syn_ack_locked(endpoint, flags, (ace & TCP_ACE_AE) != 0, packet->ecn);
			if (accecn_have != 0)
				endpoint->tcp.ecn_option_seen = 1;

			/* The SYN-ACK completes the handshake: takes its round trip and the peer's acknowledgement. */
			tcp_rtt_handshake_locked(endpoint, acknowledgement);
			endpoint->tcp.send_unacknowledged = acknowledgement;
			if (syn_only) {
				tcp_fastopen_unsend_locked(endpoint);
				endpoint->tcp.counters.fastopen_fallbacks++;
			} else {
				tcp_retransmit_reset(endpoint, &retransmit);
				if (tfo_data_sent)
					endpoint->tcp.counters.fastopen_data_accepted++;
			}

			/* The SYN's data and its Fast Open option are settled, and the peer's SYN takes a sequence number. */
			endpoint->tcp.tfo_syn_data = 0;
			endpoint->tcp.tfo_option = 0;
			endpoint->tcp.receive_next = sequence + 1U;

			/* Scaling is on when the SYN-ACK offers it too; the SYN-ACK's own window is never scaled. */
			offered_wscale = tcp_syn_offered_wscale(tcp, header_length);
			if (offered_wscale >= 0 && endpoint->tcp.wscale_offered != 0) {
				endpoint->tcp.wscale_on = 1;
				endpoint->tcp.peer_wscale = (uint8_t)offered_wscale;
			}

			/* Selective acknowledgements are on when the SYN-ACK offers them too. */
			offered_sack = tcp_syn_offered_sack(tcp, header_length);
			if (endpoint->tcp.sack_offered != 0 && offered_sack)
				endpoint->tcp.sack_on = 1;

			endpoint->tcp.peer_window = wire_get16(tcp->window);
			endpoint->tcp.send_window_sequence = sequence;
			endpoint->tcp.send_window_acknowledgement = acknowledgement;
			endpoint->tcp.state = TCP_ESTABLISHED;
			endpoint->tcp.last_receive = now;
			endpoint->tcp.active_connect_generation = 0;
			endpoint->tcp.connect_wait_deadline = 0;
			tcp_keepalive_arm_locked(endpoint, now);
			waitq_wake_all(&endpoint->tcp.inet.socket.connect_waitq);
			waitq_wake_all(&endpoint->tcp.inet.socket.send_waitq);
			poll_notify();

			/* Tells the owner of a socket that asked to be told that the connect succeeded. */
			socket_poll_notify(&endpoint->tcp.inet.socket);
			established = 1;
		}

		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);
		tcp_discard_free(&retransmit);

		/*
		 * The client's Fast Open cache learns what the SYN-ACK said: a
		 * cookie and the segment size, or, without the option, that Fast
		 * Open to this server failed for now (FreeBSD's
		 * tcp_fastopen_disable_path).
		 */
		if (established && tfo_sent) {
			tfo_cookie_length = 0;
			tfo_present = tcp_fastopen_option(tcp, header_length, tfo_cookie, &tfo_cookie_length);
			if (tfo_present && tfo_cookie_length != 0) {
				tcp_fastopen_cache_update(endpoint, tfo_cookie, tfo_cookie_length,
				    tcp_syn_offered_mss(tcp, header_length), 0);
			} else if (!tfo_present) {
				tcp_fastopen_cache_update(endpoint, NULL, 0, 0, 1);
			}
		}

		/* The data the SYN carried and the server did not take goes now. */
		if (established && syn_only)
			net_worker_wakeup();

		/* Acknowledges the handshake. */
		if (established)
			(void)tcp_send_ack(endpoint, 0);
		packet_buf_free(packet);
		socket_release(&endpoint->tcp.inet.socket);
		return 0;
	}

	/*
	 * A new connection's SYN to an orphaned connection in TIME_WAIT, its
	 * sequence number past all the old one used, ends TIME_WAIT at once:
	 * nothing of the old connection can be taken for the new one's, and
	 * the SYN goes on to the listener, if there is one (RFC 6191 without
	 * timestamps, RFC 9293 section 3.6.1).
	 *
	 * Procedure referenced: FreeBSD 14.1 sys/netinet/tcp_timewait.c
	 * (tcp_twcheck: a bare SYN beyond rcv_nxt closes the TIME_WAIT
	 * connection and the segment is looked up again).
	 */
	if ((flags & (TCP_SYN | TCP_ACK)) == TCP_SYN) {
		reopen = 0;
		release = 0;
		socket_irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

		if (endpoint->orphaned != 0 && endpoint->tcp.state == TCP_TIME_WAIT)
			reopen = tcp_sequence_before(endpoint->tcp.receive_next, sequence);
		if (reopen) {
			endpoint->tcp.state = TCP_CLOSED;
			tcp_forget_peer(endpoint);
			release = tcp_orphan_settle_locked(endpoint);
		}

		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);

		/* The old connection goes, and the SYN is taken as if it had never been. */
		if (reopen) {
			/* Drops the orphaned connection's own reference, then the lookup's. */
			if (release)
				socket_release(&endpoint->tcp.inet.socket);
			socket_release(&endpoint->tcp.inet.socket);

			/* Looks the SYN up again, which finds the listener now. */
			error = tcp_segment_input(packet, addresses);
			if (error != 0)
				return error;

			/* Succeeded: the SYN went to the listener, or was answered with a reset. */
			return 0;
		}
	}

	/*
	 * A SYN on a connection past its handshake (most often the peer's
	 * SYN-ACK sent again because the handshake's last ACK was lost) is
	 * answered by an acknowledgement and dropped (RFC 5961 section 4): the
	 * peer that lost the ACK completes its handshake on it, and a SYN from
	 * anyone else ends nothing.
	 */
	if ((flags & TCP_SYN) != 0) {
		/* Acknowledges what this end has, and drops the SYN. */
		(void)tcp_send_ack(endpoint, 0);
		packet_buf_free(packet);
		socket_release(&endpoint->tcp.inet.socket);
		return 0;
	}

	/*
	 * PAWS (RFC 7323 section 5.3): a segment whose TSval is older than
	 * the one last taken is an old duplicate and is dropped; one with
	 * data or a FIN is answered by an acknowledgement, as a segment
	 * outside the window is.  One taken renews TS.Recent.
	 */
	socket_irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);
	paws = 0;
	if (timestamped && endpoint->tcp.ts_on != 0)
		paws = tcp_paws_rejects_locked(endpoint, sequence, timestamp, now);

	/* Answers with an acknowledgement when the segment carried data. */
	if (paws) {
		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);
		if (payload_length != 0 || (flags & TCP_FIN) != 0)
			(void)tcp_send_ack(endpoint, 0);

		/* Drops the rejected segment. */
		packet_buf_free(packet);
		socket_release(&endpoint->tcp.inet.socket);
		return 0;
	}

	/*
	 * Anything arriving from the peer is proof the connection is alive, so
	 * the idle period starts over and the unanswered probes are forgotten.
	 * This includes the peer's answer to a probe of our own.
	 */
	if (endpoint->tcp.state == TCP_ESTABLISHED &&
	    endpoint->tcp.inet.socket.keepalive != 0) {
		endpoint->tcp.keepalive_probes = 0;
		endpoint->tcp.keepalive_deadline =
		    now + endpoint->tcp.keepalive_idle;
	}

	/* The segment of a connection past its handshake is counted for net.tcpstats (a merged packet as its segments). */
	endpoint->tcp.counters.segments_in += segments;

	/* Its ECN field, fed back to the peer; some ask for an acknowledgement at once. */
	ecn_ack_now = tcp_ecn_receive_locked(endpoint, packet->ecn, flags, payload_length, segments);

	/* The peer answers: the persist timer does not give it up. */
	endpoint->tcp.last_receive = now;

	/*
	 * An acknowledgement retires every segment it covers, not only the
	 * oldest, and carries the peer's current window so the next send
	 * knows how much it may put in flight.  Keeps the socket lock from
	 * the PAWS check above; a segment without ACK releases it now.
	 */
	if ((flags & TCP_ACK) != 0) {
		tcp_discard_init(&retransmit);
		endpoint->tcp.counters.acks_in += segments;

		/*
		 * The rate sample starts empty (draft-ietf-ccwg-bbr section
		 * 4.1.2.3), after a check of whether the sending ran out of data
		 * (section 4.1.2.4).
		 */
		tcp_rate_check_app_limited_locked(endpoint);
		endpoint->tcp.rs_have_sample = 0;
		endpoint->tcp.ack_rtt_us = 0;
		endpoint->tcp.ack_newly_lost = 0;
		prior_delivered_total = endpoint->tcp.rs_delivered;

		/*
		 * Where the acknowledgement lies, modulo 2^32 (RFC 9293
		 * section 3.4): past what was handed to the device (the
		 * unsent entries are not), before what is
		 * outstanding, or within it.
		 */
		sent_end = tcp_sent_end_locked(endpoint);
		acknowledges_unsent = tcp_sequence_before(sent_end, acknowledgement);

		/*
		 * Entries made unsent again after they went (a timeout's
		 * go-back-N, a Packet Too Big) that the peer had after all are
		 * sent as far as it acknowledges them, up to the most ever sent;
		 * not while a thread is sending them.
		 */
		within_max = tcp_sequence_at_or_before(acknowledgement, endpoint->tcp.send_max);
		rewound_part = 0;
		if (acknowledges_unsent && endpoint->tcp.send_flushing == 0 && within_max) {
			while (endpoint->tcp.send_unsent != 0) {
				slot = tcp_send_slot(endpoint, endpoint->tcp.send_count - endpoint->tcp.send_unsent);
				before = tcp_sequence_before(endpoint->tcp.send_queue[slot].sequence, acknowledgement);
				if (!before)
					break;
				endpoint->tcp.send_queue[slot].rewound = 0;
				endpoint->tcp.send_queue[slot].fresh = 0;
				endpoint->tcp.send_unsent--;

				/* An entry the acknowledgement stops in the middle of is sent in part only: its rest was never sent again. */
				before = tcp_sequence_before(acknowledgement,
				    endpoint->tcp.send_queue[slot].sequence + endpoint->tcp.send_queue[slot].advance);
				if (before)
					rewound_part = 1;
			}

			/* Where the acknowledgement lies now that those entries are sent. */
			sent_end = tcp_sent_end_locked(endpoint);
			acknowledges_unsent = tcp_sequence_before(sent_end, acknowledgement);
		}
		acknowledges_old = tcp_sequence_before(acknowledgement,
		    endpoint->tcp.send_unacknowledged);

		/*
		 * An acknowledgement of something not yet sent is answered by
		 * an acknowledgement, and the segment dropped (RFC 9293
		 * section 3.10.7.4); net.tcpstats counts it.
		 */
		if (acknowledges_unsent) {
			endpoint->tcp.counters.acks_outside++;
			spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);
			(void)tcp_send_ack(endpoint, 0);
			packet_buf_free(packet);
			socket_release(&endpoint->tcp.inet.socket);
			return 0;
		}

		/*
		 * One within what is outstanding retires what it covers.  An
		 * older one, overtaken on the way by a later one, is ignored,
		 * and net.tcpstats counts it; the segment's data and FIN are
		 * still taken below.
		 */
		previous_unacknowledged = endpoint->tcp.send_unacknowledged;
		previous_sacked = endpoint->tcp.sacked_bytes;
		endpoint->tcp.delivered_valid = 0;
		endpoint->tcp.delivered_retransmitted = 0;
		endpoint->tcp.delivered_reordered = 0;
		limited_wake = 0;
		if (!acknowledges_old) {
			endpoint->tcp.send_unacknowledged = acknowledgement;
			tcp_retire_acknowledged(endpoint, acknowledgement, timestamped && endpoint->tcp.ts_on != 0,
			    timestamp_echo, &retransmit, now);

			/*
			 * An entry longer than a segment that was sent again, when the
			 * acknowledgement crosses into a further segment of it: what
			 * is left of it goes again too.
			 */
			if (endpoint->tcp.recovery != 0 && endpoint->tcp.sack_on != 0 && tcp_sent_count_locked(endpoint) != 0) {
				oldest = &endpoint->tcp.send_queue[endpoint->tcp.send_first];
				segment_size = tcp_segment_size_locked(endpoint);
				pieces = 0;
				before = tcp_sequence_before(oldest->sequence, previous_unacknowledged);
				if (before)
					pieces = (previous_unacknowledged - oldest->sequence) / segment_size;
				before = tcp_sequence_before(oldest->sequence, acknowledgement);
				if (before &&
				    oldest->retransmitted != 0 &&
				    oldest->length > segment_size &&
				    (acknowledgement - oldest->sequence) / segment_size > pieces)
					rewound_part = 1;
			}

			/*
			 * What is left of an entry the acknowledgement stopped in the
			 * middle of goes now, from SND.UNA: the entry counts as sent
			 * and nothing else would send the rest before the timeout.  In
			 * a recovery with SACK it is a hole for the SACK resends; else
			 * the timer resends it at once.
			 */
			resend_part = 0;
			if (rewound_part && tcp_sent_count_locked(endpoint) != 0)
				resend_part = 1;

			/* A hole for the SACK resends, or the timer's resend unless a thread is sending. */
			if (resend_part && endpoint->tcp.sack_on != 0 && endpoint->tcp.recovery != 0) {
				oldest = &endpoint->tcp.send_queue[endpoint->tcp.send_first];
				oldest->lost = 1;
				oldest->resent = 0;
			} else if (resend_part && endpoint->tcp.send_flushing == 0) {
				if (endpoint->tcp.retransmit_immediate == 0)
					endpoint->tcp.counters.immediate_resends++;
				endpoint->tcp.retransmit_immediate = endpoint->tcp.recovery != 0 ? TCP_IMMEDIATE_LOSS : TCP_IMMEDIATE_PROBE;
				endpoint->tcp.retransmit_deadline = now;
			}
		} else {
			endpoint->tcp.counters.acks_outside++;
		}

		/*
		 * The window is taken from an acceptable acknowledgement whose
		 * segment is newer than the one the window last came from
		 * (SND.WL1 and SND.WL2), so an old one cannot set it back.
		 */
		previous_window = endpoint->tcp.peer_window;
		segment_window = tcp_segment_window_locked(endpoint, tcp);
		window_opened = 0;
		window_update = 0;
		if (!acknowledges_old)
			window_update = tcp_send_window_update_allowed_locked(endpoint, window_sequence, acknowledgement);

		/* Takes the window the segment gives. */
		if (window_update) {
			if (segment_window > endpoint->tcp.peer_window)
				window_opened = 1;
			endpoint->tcp.peer_window = segment_window;
			endpoint->tcp.send_window_sequence = window_sequence;
			endpoint->tcp.send_window_acknowledgement = acknowledgement;

			/* A closed window is counted for net.tcpstats. */
			if (endpoint->tcp.peer_window == 0)
				endpoint->tcp.counters.zero_windows_in++;
		}

		/*
		 * The SACK blocks mark the segments the peer holds above the
		 * acknowledgement (RFC 6675 section 4): how many it newly
		 * reports, or -1 when it carries none.
		 */
		sack_new = -1;
		if (endpoint->tcp.sack_on != 0 && !acknowledges_old)
			sack_new = tcp_sack_take_locked(endpoint, tcp, header_length, now);

		/*
		 * A D-SACK (RFC 2883) is counted for net.tcpstats, widens RACK's
		 * reordering window, and shows a resend since the last cut
		 * needless (RFC 3708).
		 */
		dsack_any = 0;
		if (endpoint->tcp.sack_on != 0 && !acknowledges_old) {
			dsack_any = tcp_dsack_present(tcp, header_length, acknowledgement, &dsack_end);
			if (dsack_any) {
				endpoint->tcp.counters.dsacks_in++;
				tcp_undo_dsack_locked(endpoint, dsack_end);
			}
		}

		/*
		 * A tail loss probe's outcome (RFC 8985 section 7.4): a D-SACK
		 * of what it sent again says nothing was lost.
		 */
		if (endpoint->tcp.tlp_out != 0 && !acknowledges_old) {
			dsack = 0;
			if (endpoint->tcp.sack_on != 0)
				dsack = tcp_dsack_covers(tcp, header_length, acknowledgement, endpoint->tcp.tlp_start, endpoint->tcp.tlp_end);
			tcp_tlp_ack_locked(endpoint, acknowledgement, previous_unacknowledged, sack_new, dsack);
		}

		/*
		 * So is a duplicate acknowledgement: one that takes nothing new
		 * while data waits and carries no SYN or FIN.  With SACK it is
		 * RFC 6675 section 2's: one that reports a segment newly held,
		 * whatever its window or payload (a D-SACK alone, or a window
		 * update alone, answers no loss).  Without SACK, or with an
		 * acknowledgement that carries no SACK option, it is RFC 5681
		 * section 2's: no data and the window as it was.
		 */
		sent = tcp_sent_count_locked(endpoint);
		duplicate = 0;
		if (retransmit.count == 0 &&
		    acknowledgement == previous_unacknowledged &&
		    sent != 0 &&
		    (flags & (TCP_SYN | TCP_FIN)) == 0) {
			if (sack_new > 0)
				duplicate = 1;
			else if (sack_new < 0 && endpoint->tcp.peer_window == previous_window && payload_length == 0)
				duplicate = 1;
		}

		/*
		 * An acknowledgement into the middle of the oldest segment moved
		 * SND.UNA without taking a segment: it is no duplicate, and the
		 * duplicates in a row start over.
		 */
		moved = tcp_sequence_before(previous_unacknowledged, acknowledgement);
		if (moved)
			endpoint->tcp.duplicate_acks = 0;

		/* The timestamps show the first resend since a cut needless, and the cut is undone (RFC 3522). */
		eifel_output = 0;
		if (endpoint->tcp.eifel_state == TCP_EIFEL_SENT && !acknowledges_old)
			eifel_output = tcp_eifel_ack_locked(endpoint, acknowledgement, timestamped, timestamp_echo, now);

		/* Wakes the sender when the Eifel state asks for output. */
		if (eifel_output)
			limited_wake = 1;

		/* F-RTO's decisions on the acknowledgements after a timeout (RFC 5682 section 2). */
		frto_output = 0;
		if (endpoint->tcp.frto_state != 0 && !acknowledges_old)
			frto_output = tcp_frto_ack_locked(endpoint, acknowledgement, moved, now);

		/* Wakes the sender when F-RTO asks for output. */
		if (frto_output)
			limited_wake = 1;

		/*
		 * A duplicate counts towards a fast retransmit only while the
		 * oldest segment fits the window (the answers to a
		 * closed window are not losses) and outside the duplicates of a
		 * recover a timeout ended at.  Duplicates that do
		 * not count leave the count as it is.
		 */
		counted = 0;
		if (duplicate) {
			endpoint->tcp.counters.duplicate_acks_in++;
			counted = tcp_oldest_fits_window_locked(endpoint);
		}

		/* Not the duplicates of the recover a timeout ended at. */
		if (counted && endpoint->tcp.dupack_guard != 0 && acknowledgement == endpoint->tcp.dupack_guard_sequence)
			counted = 0;

		/* One more in a row. */
		if (counted)
			endpoint->tcp.duplicate_acks++;

		/*
		 * The third duplicate in a row outside a recovery has the oldest
		 * segment resent at once (RFC 5681 section 3.2, RFC 6582 section
		 * 3.2) and starts a recovery up to what has been sent.  recover is
		 * not compared outside a recovery.
		 */
		fast = 0;
		if (counted && endpoint->tcp.duplicate_acks == TCP_DUPLICATE_ACKS_FAST && endpoint->tcp.recovery == 0 &&
		    !(endpoint->tcp.sack_on != 0 && tcp_rack_enabled != 0))
			fast = 1;

		/* The fast retransmit: the window halved, a recovery up to what was sent, and the oldest resent at once. */
		if (fast)
			tcp_recovery_enter_locked(endpoint, 1);

		/*
		 * With SACK and RACK on, only RACK's lost marks start a recovery
		 * (RFC 8985 section 9.2 rules RFC 6675's algorithm out beside
		 * RACK-TLP; its DupThresh is RACK's reordering window of 0, section
		 * 6.2 step 4, and Linux marks losses by RACK alone in that case).
		 * With RACK off the scoreboard's IsLost of the oldest segment
		 * (RFC 6675) or three duplicates start it.
		 */
		sack_lost = 0;
		if (endpoint->tcp.sack_on != 0 && !acknowledges_old) {
			sack_lost = tcp_rack_detect_locked(endpoint, dsack_any, now);
			oldest_lost = 0;
			if (tcp_rack_enabled == 0 && endpoint->tcp.recovery == 0 && sack_new > 0)
				oldest_lost = tcp_sack_oldest_lost_locked(endpoint);

			/*
			 * Marks the loss that the SACK blocks show (RACK off): the oldest
			 * segment is lost for the recovery that follows, as RACK would
			 * mark it.
			 */
			if (oldest_lost) {
				sack_lost = 1;
				oldest = &endpoint->tcp.send_queue[endpoint->tcp.send_first];
				oldest->lost = 1;
				oldest->resent = 0;
				tcp_rate_lost_locked(endpoint, oldest);
			}
		}

		/* Enough SACKed data below the oldest segment starts a recovery. */
		if (sack_lost && endpoint->tcp.recovery == 0)
			tcp_recovery_enter_locked(endpoint, 0);

		/*
		 * ECN's feedback (RFC 3168, RFC 9768), from an acknowledgement
		 * not overtaken: what it delivered, cumulatively and by SACK,
		 * tells one that says something new.
		 */
		if (endpoint->tcp.ecn_on != TCP_ECN_STATE_NONE && !acknowledges_old) {
			ecn_delivered = 0;
			if (moved)
				ecn_delivered = acknowledgement - previous_unacknowledged;

			/* Adds the bytes the SACK blocks newly delivered. */
			if (endpoint->tcp.sacked_bytes >= previous_sacked)
				ecn_delivered += endpoint->tcp.sacked_bytes - previous_sacked;
			else if (ecn_delivered >= previous_sacked - endpoint->tcp.sacked_bytes)
				ecn_delivered -= previous_sacked - endpoint->tcp.sacked_bytes;

			/* Hands the delivered bytes to the ECN state. */
			tcp_ecn_ack_locked(endpoint, flags, ace, ecn_delivered, accecn_have, accecn_fields);
		}

		/* PRR's share of the window for this acknowledgement: what it delivered, cumulatively and by SACK. */
		if (endpoint->tcp.prr_on != 0) {
			delivered = acknowledgement - previous_unacknowledged;
			if (!moved)
				delivered = 0;

			/* Adds the bytes the SACK blocks newly delivered. */
			if (endpoint->tcp.sacked_bytes >= previous_sacked)
				delivered += endpoint->tcp.sacked_bytes - previous_sacked;
			else if (delivered >= previous_sacked - endpoint->tcp.sacked_bytes)
				delivered -= previous_sacked - endpoint->tcp.sacked_bytes;

			/* Hands the delivered bytes to PRR. */
			tcp_prr_ack_locked(endpoint, delivered);
			if (endpoint->tcp.send_unsent != 0) {
				endpoint->tcp.output_retry_on_pass = 1;
				if (endpoint->tcp.output_retry_deadline == 0)
					endpoint->tcp.output_retry_deadline = now;

				/* Wakes the sender to use the room. */
				limited_wake = 1;
			}
		}

		/* The rate sample made, and BBR's model and window and rate from it. */
		if (!acknowledges_old)
			tcp_rate_ack_locked(endpoint, prior_delivered_total);

		/*
		 * Limited Transmit (RFC 3042): the first and second duplicates in
		 * a row outside a recovery each let one new segment beyond the
		 * window go, so a small flight still brings the duplicates a fast
		 * retransmit needs.  An acknowledgement that moves ends it.
		 */
		if (moved || endpoint->tcp.recovery != 0)
			endpoint->tcp.limited_transmit = 0;

		/* A duplicate below the fast retransmit threshold lets one new segment beyond the window go. */
		if (counted &&
		    endpoint->tcp.recovery == 0 &&
		    endpoint->tcp.duplicate_acks < TCP_DUPLICATE_ACKS_FAST) {
			endpoint->tcp.limited_transmit = endpoint->tcp.duplicate_acks * tcp_segment_size_locked(endpoint);
			if (endpoint->tcp.send_unsent != 0) {
				endpoint->tcp.output_retry_on_pass = 1;
				if (endpoint->tcp.output_retry_deadline == 0)
					endpoint->tcp.output_retry_deadline = now;

				/* Wakes the sender to use the room. */
				limited_wake = 1;
			}
		}

		/*
		 * The oldest segment went out last as a probe of a window that
		 * could not take it, and the window now takes it
		 * (after any acknowledgement): the peer refused it,
		 * so it is sent again now, and the backoff of the closed window
		 * ends.  Any other reopened window says nothing of
		 * what the peer took, and the resend it used to bring was a
		 * spurious one.
		 */
		reprobe = 0;
		if (sent != 0 && endpoint->tcp.retransmit_immediate == 0)
			reprobe = tcp_probe_fits_locked(endpoint);
		if (reprobe) {
			endpoint->tcp.send_queue[endpoint->tcp.send_first].probe = 0;
			endpoint->tcp.rto_backoff = 0;
			tcp_persist_leave_locked(endpoint);
			endpoint->tcp.retransmit_deadline = now;
			endpoint->tcp.retransmit_immediate = TCP_IMMEDIATE_PROBE;
			endpoint->tcp.counters.immediate_resends++;
		}

		/* A recovery with SACK resends the holes the blocks show (RFC 6675 section 5). */
		sack_resend = 0;
		if (endpoint->tcp.sack_on != 0 && endpoint->tcp.recovery != 0)
			sack_resend = 1;

		/* No new data passes the holes on another CPU before they are resent. */
		if (sack_resend)
			endpoint->tcp.resend_waits = TCP_RESEND_WAITS_WINDOW;

		/*
		 * A writer waits for room in flight, which an acknowledgement
		 * makes by retiring segments or by reopening the window; a
		 * window update alone retires nothing but must wake it too.  It
		 * is woken once a good part of the room is free, not for every
		 * acknowledgement: each write then queues many segments.  With
		 * PRR reducing the window each acknowledgement may make room
		 * for new data (PRR's sndcnt); in a fast recovery with SACK
		 * the writer is woken once the holes are resent, below.
		 */
		retired = retransmit.count != 0;
		wake = 0;
		if (retired || window_opened || (endpoint->tcp.prr_on != 0 && !sack_resend))
			wake = tcp_send_wake_due_locked(endpoint);

		/*
		 * An immediate resend this acknowledgement made due (or left
		 * due) goes out in a pass of the worker now, not at its next
		 * tick.
		 */
		if (endpoint->tcp.retransmit_immediate != 0 &&
		    endpoint->tcp.retransmit_deadline <= now &&
		    tcp_sent_count_locked(endpoint) != 0)
			limited_wake = 1;

		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);
		if (retired)
			tcp_discard_free(&retransmit);
		if (wake)
			socket_wake_send(&endpoint->tcp.inet.socket);

		/* The worker sends what Limited Transmit and an immediate resend let go. */
		if (limited_wake)
			tcp_timer_pass_request();

		/* Resends the holes outside the socket lock, then wakes a writer for the room they left. */
		if (sack_resend) {
			tcp_sack_resend(endpoint);
			tcp_recovery_writer_wake(endpoint);
		}
	} else {
		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);
	}

	/* A segment without data whose CE marks call for an acknowledgement gets one at once (RFC 9768 section 3.2.2.5.1). */
	if (ecn_ack_now && payload_length == 0)
		(void)tcp_send_ack(endpoint, 0);

	/*
	 * In-order payload is queued and then acknowledged; a read shutdown
	 * discards it.  Only payload that was actually queued moves
	 * receive_next: a segment the receive queue has no room for is left
	 * unacknowledged, so the peer sends it again instead of believing it
	 * delivered.  The acknowledgement goes out either way, carrying the
	 * window as it now stands.
	 */
	if (payload_length != 0) {
		socket_irq = spin_lock_irqsave(
		    &endpoint->tcp.inet.socket.lock);
		accept_payload = sequence == endpoint->tcp.receive_next;
		discard_payload = endpoint->tcp.inet.socket.read_shutdown;
		old_payload = tcp_sequence_at_or_before(sequence + (uint32_t)payload_length,
		    endpoint->tcp.receive_next);

		/*
		 * New data for a connection whose file is closed, before the
		 * peer's FIN, has no reader: the peer is told with a reset that
		 * it was lost, and the connection is dropped (RFC 1122 section
		 * 4.2.2.13, the half-duplex close).
		 *
		 * Procedure referenced: FreeBSD 14.1 sys/netinet/tcp_input.c
		 * (tcp_do_segment: new data for a socket without a file
		 * reference past CLOSE_WAIT closes the connection and drops the
		 * segment with a reset).
		 */
		abort_payload = 0;
		if (endpoint->orphaned != 0 && !old_payload) {
			if (endpoint->tcp.state == TCP_FIN_WAIT_1 ||
			    endpoint->tcp.state == TCP_FIN_WAIT_2)
				abort_payload = 1;
		}

		/* The connection is dropped; the reset goes once the lock is released. */
		if (abort_payload) {
			tcp_discard_init(&retransmit);
			tcp_retransmit_reset(endpoint, &retransmit);
			endpoint->tcp.state = TCP_CLOSED;
			tcp_forget_peer(endpoint);
			spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);
			tcp_discard_free(&retransmit);
			tcp_send_reset(addresses, tcp, payload_length);
			tcp_orphan_release(endpoint);
			packet_buf_free(packet);
			socket_release(&endpoint->tcp.inet.socket);
			return 0;
		}

		/*
		 * A merged packet was taken whole only at receive_next, which
		 * nothing but this worker moves; should it not start there now,
		 * its segments are refused and left for the peer to send again.
		 */
		if (segments > 1 && !accept_payload) {
			endpoint->tcp.counters.receive_refused += segments;
			spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);
			(void)tcp_send_ack(endpoint, 0);
			goto payload_done;
		}

		/*
		 * Nothing follows the peer's FIN: data past it is ignored and
		 * only acknowledged (RFC 9293 section 3.10.7.4, the seventh
		 * step), which keeps receive_next at the FIN that TIME_WAIT
		 * waits for again.
		 */
		after_fin = 0;
		if (endpoint->tcp.state == TCP_CLOSE_WAIT ||
		    endpoint->tcp.state == TCP_CLOSING ||
		    endpoint->tcp.state == TCP_LAST_ACK ||
		    endpoint->tcp.state == TCP_TIME_WAIT)
			after_fin = 1;

		/*
		 * A segment that starts before receive_next and ends after it
		 * (a resend the peer cut differently, or one that overlaps a
		 * part already taken) has its part already taken cut off, and
		 * the rest is taken in order (RFC 9293 section 3.10.7.4).
		 */
		overlap = 0;

		/*
		 * The peer's segment size is measured from the segment as it came
		 * (a merged packet's head stands for the segments' size; its flags
		 * lack the last segment's PSH, so none is read from them).
		 */
		note_flags = flags;
		if (segments > 1)
			note_flags = (uint8_t)(flags & ~TCP_PSH);
		tcp_receive_segment_note_locked(endpoint, (uint32_t)head_payload, note_flags);
		if (!after_fin && !accept_payload && !old_payload) {
			starts_before = tcp_sequence_before(sequence, endpoint->tcp.receive_next);
			if (starts_before)
				overlap = endpoint->tcp.receive_next - sequence;
		}

		/*
		 * What was taken already, wholly or in part, is reported once as
		 * a duplicate (D-SACK, RFC 2883 section 4): the peer learns its
		 * resend was not needed.
		 */
		if (endpoint->tcp.sack_on != 0 &&
		    !after_fin &&
		    (old_payload || overlap != 0)) {
			endpoint->tcp.dsack_start = sequence;
			endpoint->tcp.dsack_end = endpoint->tcp.receive_next;

			/* A segment taken wholly is reported to its end, one taken in part to where it was cut. */
			if (old_payload)
				endpoint->tcp.dsack_end = sequence + (uint32_t)payload_length;
			endpoint->tcp.dsack_pending = 1;
		}

		/* The segment then starts at receive_next, shorter by the part cut off. */
		if (overlap != 0) {
			sequence = endpoint->tcp.receive_next;
			payload_length -= overlap;
			accept_payload = 1;
		}

		/* A segment taken already, or one ahead of a gap, is counted for net.tcpstats. */
		if (!accept_payload && old_payload)
			endpoint->tcp.counters.old_segments_in++;
		else if (!accept_payload)
			endpoint->tcp.counters.out_of_order_in++;
		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);

		/* Data past the peer's FIN is only acknowledged. */
		if (after_fin) {
			(void)tcp_send_ack(endpoint, 0);
			goto payload_done;
		}

		/*
		 * A segment wholly before receive_next was already taken; the
		 * peer sends it again because it did not see the acknowledgement,
		 * so it gets one (RFC 793).
		 */
		if (!accept_payload && old_payload) {
			(void)tcp_send_ack(endpoint, 0);
			goto payload_done;
		}

		/*
		 * A segment ahead of receive_next (one before it was lost) is
		 * kept until the gap is filled, and the peer is told of the gap
		 * at once by a duplicate acknowledgement (RFC 5681 section 4.2),
		 * so that it resends the one segment missing after three of them
		 * rather than the whole window after its timer.  A
		 * duplicate acknowledgement retires nothing and restarts no
		 * timer of this end's own sender (tcp_retire_acknowledged).
		 */
		if (!accept_payload) {
			pulled = NULL;
			if (!discard_payload)
				pulled = packet_buf_pull(packet, header_length);
			if (pulled != NULL)
				tcp_reorder_keep(endpoint, &packet, sequence);
			(void)tcp_send_ack(endpoint, 1);
			goto payload_done;
		}

		/* The header comes off, and with it any part of the payload already taken. */
		pulled = packet_buf_pull(packet, header_length + overlap);
		if (pulled == NULL) {
			packet_buf_free(packet);
			socket_release(&endpoint->tcp.inet.socket);
			return EINVAL;
		}

		/*
		 * Queued with receive_next moved past it in the same hold of
		 * the socket lock, so that no segment sent meanwhile tells of
		 * the old receive_next with a window this payload already
		 * narrowed (to the peer a duplicate acknowledgement).
		 */
		queued = 1;
		advanced = 0;
		queued_bytes = payload_length;
		refused_segments = 0;
		if (!discard_payload && segments > 1) {
			/* A merged packet's payloads, each its own packet in the queue. */
			enqueue_error = tcp_enqueue_merged(endpoint, packet, &queued_bytes, &refused_segments);
			packet = NULL;
			queued = 0;

			/* The head's payload queued has moved receive_next, and those after it that were. */
			if (enqueue_error == 0) {
				queued = 1;
				advanced = 1;
			}
		} else if (!discard_payload) {
			enqueue_error = socket_enqueue_stream_advance(&endpoint->tcp.inet.socket, packet,
			    &endpoint->tcp.receive_next);
			packet = NULL;
			queued = 0;

			/* A payload that was queued has moved receive_next already. */
			if (enqueue_error == 0) {
				queued = 1;
				advanced = 1;
			}
		}

		/* A discarded payload moves receive_next here; a queued one is counted. */
		socket_irq = spin_lock_irqsave(
		    &endpoint->tcp.inet.socket.lock);

		/* A payload that was discarded still moves receive_next past it. */
		if (queued && !advanced && endpoint->tcp.receive_next == sequence)
			endpoint->tcp.receive_next += (uint32_t)payload_length;

		/* A payload taken is counted; data has come, so ACE carries the counter from now on. */
		if (queued) {
			endpoint->tcp.counters.data_bytes_in += queued_bytes;
			endpoint->tcp.last_data_in_ticks = now;
			endpoint->tcp.ecn_handshake_ace = 0;
		}

		/* A payload queued in order may end a measurement of the receive buffer's sizing. */
		if (advanced)
			tcp_receive_tune_locked(endpoint);

		/* A segment the receive queue had no room for is counted for net.tcpstats. */
		if (!queued)
			endpoint->tcp.counters.receive_refused += segments;
		else
			endpoint->tcp.counters.receive_refused += refused_segments;

		/* Segments kept ahead of a gap mean this one filled it, or part of it. */
		gap_filled = endpoint->tcp.reorder_count != 0;
		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);

		/*
		 * The segments kept ahead that now follow on, then one
		 * acknowledgement for all: at once for a segment that filled a gap
		 * (RFC 5681 section 4.2) or that the queue refused, wholly or in
		 * part, else delayed to the second segment (a merged packet counts
		 * as its segments) or the end of the batch of input.
		 */
		if (queued)
			tcp_reorder_drain(endpoint, discard_payload, now);

		/* Acknowledges at once, or delays the acknowledgement. */
		if (!queued || gap_filled || ecn_ack_now || refused_segments != 0)
			(void)tcp_send_ack(endpoint, 0);
		else
			tcp_ack_delay(endpoint, segments);

		/* A segment the queue did not keep goes on to the FIN. */
		if (!queued)
			goto fin_done;
	}

payload_done:
	/* An in-order FIN advances the state and queues an end-of-file marker. */
	if ((flags & TCP_FIN) != 0) {
		socket_irq = spin_lock_irqsave(
		    &endpoint->tcp.inet.socket.lock);
		accept_fin = sequence + (uint32_t)payload_length ==
		    endpoint->tcp.receive_next;

		/*
		 * The peer's FIN moves the state on (RFC 9293 section 3.10.7.4,
		 * the eighth step): to CLOSE_WAIT before this end's FIN, to
		 * TIME_WAIT once this end's FIN is taken, and to CLOSING when
		 * both FINs crossed and this end's is not taken yet.
		 */
		fin_acknowledged = 0;
		if (endpoint->tcp.send_unacknowledged == endpoint->tcp.send_next)
			fin_acknowledged = 1;
		if (accept_fin) {
			endpoint->tcp.receive_next++;
			if (endpoint->tcp.state == TCP_ESTABLISHED) {
				endpoint->tcp.state = TCP_CLOSE_WAIT;
			} else if (endpoint->tcp.state == TCP_FIN_WAIT_1 && !fin_acknowledged) {
				endpoint->tcp.state = TCP_CLOSING;
			} else if (endpoint->tcp.state == TCP_FIN_WAIT_1 ||
			    endpoint->tcp.state == TCP_FIN_WAIT_2) {
				tcp_time_wait_enter_locked(endpoint, now);
			}
		}

		/*
		 * The peer's FIN sent again in TIME_WAIT, its acknowledgement
		 * lost, starts 2MSL over (RFC 9293 section 3.10.7.4): the
		 * acknowledgement below may be lost too.
		 */
		if (!accept_fin && endpoint->tcp.state == TCP_TIME_WAIT)
			endpoint->close_deadline = now + kern_ms_to_ticks(TCP_TIME_WAIT_MS);

		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);

		/*
		 * A FIN that is not the next thing, most often one sent again
		 * because the acknowledgement of the first was lost, is answered
		 * the same way; left unanswered, the peer repeats it forever.
		 */
		if (!accept_fin) {
			(void)tcp_send_ack(endpoint, 0);
			goto fin_done;
		}

		/* Acknowledges the FIN, and tells the reader of the end. */
		(void)tcp_send_ack(endpoint, 0);
		eof = packet_buf_alloc(0);
		if (eof != NULL)
			(void)socket_enqueue_packet(&endpoint->tcp.inet.socket,
			    eof);
		else
			socket_wake_receive(&endpoint->tcp.inet.socket);
	}

fin_done:
	/*
	 * A fully acknowledged FIN of ours advances the closing states, and an
	 * orphaned connection that has closed drops its own reference.  An
	 * established connection with its file open has neither to advance nor
	 * an orphan reference to drop; a concurrent close on another CPU
	 * starts from ESTABLISHED after this load, and the peer's ACK for its
	 * FIN arrives on a later segment.
	 */
	state = __atomic_load_n(&endpoint->tcp.state, __ATOMIC_RELAXED);
	orphaned = __atomic_load_n(&endpoint->orphaned, __ATOMIC_RELAXED);
	release = 0;
	if (state != TCP_ESTABLISHED || orphaned != 0U) {
		socket_irq = spin_lock_irqsave(&endpoint->tcp.inet.socket.lock);

		fin_acknowledged = 0;
		if (endpoint->tcp.send_unacknowledged == endpoint->tcp.send_next)
			fin_acknowledged = 1;
		if (fin_acknowledged) {
			if (endpoint->tcp.state == TCP_FIN_WAIT_1)
				tcp_fin_wait_2_enter_locked(endpoint, now);
			else if (endpoint->tcp.state == TCP_CLOSING)
				tcp_time_wait_enter_locked(endpoint, now);
			else if (endpoint->tcp.state == TCP_LAST_ACK)
				endpoint->tcp.state = TCP_CLOSED;
		}
		release = tcp_orphan_settle_locked(endpoint);

		spin_unlock_irqrestore(&endpoint->tcp.inet.socket.lock, socket_irq);
	}

	/* Drops the orphaned connection's own reference once it has closed. */
	if (release)
		socket_release(&endpoint->tcp.inet.socket);

	/* Frees a packet that was not queued and drops the lookup reference. */
	if (packet != NULL)
		packet_buf_free(packet);
	socket_release(&endpoint->tcp.inet.socket);
	return 0;
}

/*
 * The receive fast path: takes a segment carrying the next data in order on
 * an established connection that has nothing of its own out, with nothing
 * that any step of tcp_segment_input would have to decide, and does in one
 * hold of the socket lock what those steps would do to it.  A packet GRO
 * merged is taken whole the same way.  Reports whether it took it, the
 * packet then consumed; 0 leaves the packet and the connection as they were.
 */
static int
tcp_input_fast(
	struct tcp_endpoint *endpoint,
	struct packet_buf *packet,
	const struct tcp_wire *tcp,
	const struct tcp_input_facts *facts)
{
	struct socket *socket;
	const uint8_t *options;
	unsigned long irq;
	uint64_t now;
	uint64_t prior_delivered;
	struct packet_buf *spent;
	struct packet_buf *following;
	size_t queued;
	unsigned refused;
	unsigned owed;
	uint8_t note_flags;
	void *pulled;
	int listing;
	int allowed;
	int takes;

	/* Only data. */
	if (facts->payload_length == 0)
		return 0;

	/* Only an ACK, at most with a PSH (GRO merged only segments with these, a PSH on the last). */
	if ((facts->flags & (uint8_t)~TCP_PSH) != TCP_ACK)
		return 0;

	/* Nor with the AE bit, which is in the data offset byte. */
	if ((tcp->data_offset & TCP_AE_BIT) != 0)
		return 0;

	/* No options, or NOP, NOP and the timestamps alone. */
	if (facts->header_length != sizeof(*tcp)) {
		if (facts->header_length != sizeof(*tcp) + TCP_TIMESTAMP_BYTES)
			return 0;

		/* The usual layout of the timestamps. */
		options = (const uint8_t *)(tcp + 1);
		if (options[0] != TCP_OPTION_NOP ||
		    options[1] != TCP_OPTION_NOP ||
		    options[2] != TCP_OPTION_TIMESTAMP ||
		    options[3] != TCP_TIMESTAMP_LENGTH)
			return 0;
	}

	/* The connection judges it and takes it in one hold of its lock. */
	now = facts->now;
	socket = &endpoint->tcp.inet.socket;
	irq = spin_lock_irqsave(&socket->lock);

	takes = tcp_input_fast_takes_locked(endpoint, tcp, facts);
	if (!takes) {
		spin_unlock_irqrestore(&socket->lock, irq);
		return 0;
	}

	/* The header comes off; nothing below declines. */
	pulled = packet_buf_pull(packet, facts->header_length);
	if (pulled == NULL) {
		spin_unlock_irqrestore(&socket->lock, irq);
		return 0;
	}

	/* TS.Recent renews from it (PAWS was asked and does not refuse it). */
	if (endpoint->tcp.ts_on != 0)
		(void)tcp_paws_rejects_locked(endpoint, facts->sequence, facts->timestamp, now);

	/* The peer is alive: the keepalive's idle time starts over. */
	if (socket->keepalive != 0) {
		endpoint->tcp.keepalive_probes = 0;
		endpoint->tcp.keepalive_deadline = now + endpoint->tcp.keepalive_idle;
	}

	/* Counted as a segment and an acknowledgement in; without ECN it says nothing of marks. */
	endpoint->tcp.counters.segments_in += facts->segments;
	endpoint->tcp.counters.acks_in += facts->segments;
	(void)tcp_ecn_receive_locked(endpoint, packet->ecn, facts->flags, facts->payload_length, facts->segments);
	endpoint->tcp.last_receive = now;

	/* The acknowledgement's rate sample starts empty, as for any. */
	tcp_rate_check_app_limited_locked(endpoint);
	endpoint->tcp.rs_have_sample = 0;
	endpoint->tcp.ack_rtt_us = 0;
	endpoint->tcp.ack_newly_lost = 0;
	endpoint->tcp.delivered_valid = 0;
	endpoint->tcp.delivered_retransmitted = 0;
	endpoint->tcp.delivered_reordered = 0;
	prior_delivered = endpoint->tcp.rs_delivered;

	/* It acknowledges nothing new, nothing being out: the peer answers, so the attempts start over. */
	endpoint->tcp.retransmit_count = 0;
	endpoint->tcp.retransmit_since = 0;
	endpoint->tcp.retransmit_refused = 0;

	/* The window is the one already held; a newer segment moves the point it came from. */
	allowed = tcp_send_window_update_allowed_locked(endpoint, facts->window_sequence, facts->acknowledgement);
	if (allowed) {
		endpoint->tcp.send_window_sequence = facts->window_sequence;
		endpoint->tcp.send_window_acknowledgement = facts->acknowledgement;

		/* A closed window is counted for net.tcpstats. */
		if (endpoint->tcp.peer_window == 0)
			endpoint->tcp.counters.zero_windows_in++;
	}

	/* RACK's state, and the end of a rate sample that delivered nothing. */
	if (endpoint->tcp.sack_on != 0)
		(void)tcp_rack_detect_locked(endpoint, 0, now);
	tcp_rate_ack_locked(endpoint, prior_delivered);

	/*
	 * The peer's segment size is measured from the segment as it came (a
	 * merged packet's head stands for the segments' size; its flags lack
	 * the last segment's PSH, so none is read from them).
	 */
	note_flags = facts->flags;
	if (facts->segments > 1U)
		note_flags = (uint8_t)(note_flags & ~TCP_PSH);
	tcp_receive_segment_note_locked(endpoint, (uint32_t)facts->head_payload, note_flags);

	/* The payload goes on the queue, receive_next past it; the queue was asked whether it takes it. */
	queued = tcp_input_fast_queue_locked(endpoint, packet, &spent, &refused);
	owed = 0;
	listing = 0;
	if (queued != 0) {
		endpoint->tcp.counters.data_bytes_in += queued;
		endpoint->tcp.last_data_in_ticks = now;
		endpoint->tcp.ecn_handshake_ace = 0;

		/* It may end a measurement of the receive buffer's sizing. */
		tcp_receive_tune_locked(endpoint);
	}

	/* A segment the queue had no room for is counted; all taken, they are owed an acknowledgement. */
	if (refused != 0)
		endpoint->tcp.counters.receive_refused += refused;
	else
		owed = tcp_ack_owe_locked(endpoint, facts->segments, &listing);

	spin_unlock_irqrestore(&socket->lock, irq);

	/* The packets the queue did not keep. */
	while (spent != NULL) {
		following = spent->gro_next;
		spent->gro_next = NULL;
		packet_buf_free(spent);
		spent = following;
	}

	/* Tells the pollers of what was queued. */
	if (queued != 0)
		socket_poll_notify(socket);

	/* A refusal is answered at once with what was taken so far; else acknowledges, now or delayed. */
	if (refused != 0)
		(void)tcp_send_ack(endpoint, 0);
	else
		tcp_ack_owed_send(endpoint, owed, listing);

	/* Succeeded: taken. */
	return 1;
}

/*
 * Queues on the receive stream the payloads of a packet the receive fast
 * path takes, the head's header off and after it those GRO chained to it,
 * each as its own packet and receive_next past it.  Those after a payload
 * the queue refused are refused too, since queued they would leave a gap.
 * The packets the queue did not keep (their bytes copied into the waiting
 * one, or refused) are chained on *spent for the caller to free; *refused
 * counts the segments refused.  Reports the bytes queued.  The caller holds
 * the socket lock.
 */
static size_t
tcp_input_fast_queue_locked(
	struct tcp_endpoint *endpoint,
	struct packet_buf *packet,
	struct packet_buf **spent,
	unsigned *refused)
{
	struct packet_buf *segment;
	struct packet_buf *following;
	size_t length;
	size_t queued;
	int copied;
	int error;

	/* Each payload in turn, detached from the others. */
	*spent = NULL;
	*refused = 0;
	queued = 0;
	segment = packet;
	while (segment != NULL) {
		following = segment->gro_next;
		segment->gro_next = NULL;
		segment->gro_segs = 0;
		length = segment->length;
		copied = 0;
		error = ENOBUFS;
		if (*refused == 0) {
			error = socket_enqueue_stream_locked(&endpoint->tcp.inet.socket, segment,
			    &endpoint->tcp.receive_next, &copied);
		}

		/* Counts what was taken, and what was not. */
		if (error == 0)
			queued += length;
		else
			*refused += 1U;

		/* One the queue did not keep waits to be freed. */
		if (error != 0 || copied) {
			segment->gro_next = *spent;
			*spent = segment;
		}

		segment = following;
	}

	/* Succeeded: the bytes queued. */
	return queued;
}

/*
 * Reports whether the connection is in the state the receive fast path asks
 * for, for a segment tcp_input_fast has found of the right shape; changes
 * nothing of the connection.  The caller holds the socket lock.
 */
static int
tcp_input_fast_takes_locked(
	const struct tcp_endpoint *endpoint,
	const struct tcp_wire *tcp,
	const struct tcp_input_facts *facts)
{
	const struct socket *socket;
	uint32_t window;
	int old;
	int takes;

	/* An established connection. */
	socket = &endpoint->tcp.inet.socket;
	if (endpoint->tcp.state != TCP_ESTABLISHED)
		return 0;

	/* Accepted, and with its file open. */
	if (endpoint->orphaned != 0 || endpoint->tcp.listener != NULL)
		return 0;

	/* Still reading. */
	if (socket->read_shutdown != 0 || socket->lifecycle != SOCKET_OPEN)
		return 0;

	/* The next data in order. */
	if (facts->sequence != endpoint->tcp.receive_next)
		return 0;

	/* With nothing kept past a gap, and no duplicate to report. */
	if (endpoint->tcp.reorder_count != 0 || endpoint->tcp.dsack_pending != 0)
		return 0;

	/* It acknowledges what was acknowledged already. */
	if (facts->acknowledgement != endpoint->tcp.send_unacknowledged)
		return 0;

	/* This end has nothing to send or out. */
	if (endpoint->tcp.send_count != 0)
		return 0;

	/* The window is the one held. */
	window = tcp_segment_window_locked(endpoint, tcp);
	if (window != endpoint->tcp.peer_window)
		return 0;

	/* No ECN. */
	if (endpoint->tcp.ecn_on != TCP_ECN_STATE_NONE)
		return 0;

	/* No loss recovery under way. */
	if (endpoint->tcp.recovery != 0 || endpoint->tcp.prr_on != 0)
		return 0;

	/* No F-RTO or tail loss probe waiting for its answer. */
	if (endpoint->tcp.frto_state != 0 || endpoint->tcp.tlp_out != 0)
		return 0;

	/* No Limited Transmit, and no resend due at once. */
	if (endpoint->tcp.limited_transmit != 0 || endpoint->tcp.retransmit_immediate != 0)
		return 0;

	/* No Eifel detection running. */
	if (endpoint->tcp.eifel_state != TCP_EIFEL_NONE)
		return 0;

	/* With timestamps on, it carries them and PAWS does not refuse it. */
	if (endpoint->tcp.ts_on != 0) {
		if (!facts->timestamped)
			return 0;

		/* An old duplicate is the long way's to refuse. */
		old = tcp_paws_old_locked(endpoint, facts->timestamp, facts->now);
		if (old)
			return 0;
	}

	/* The receive queue takes it. */
	takes = socket_stream_takes_locked(socket, facts->payload_length, facts->segments);
	if (!takes)
		return 0;

	/* Succeeded: the fast path's. */
	return 1;
}

/*
 * Answers a segment that belongs to no connection with a reset (RFC 793).
 *
 * The peer of a connection this end has already freed would otherwise
 * repeat its segment, a FIN most often, until its own timers give up.  A
 * reset is never answered, so two ends cannot exchange them forever.
 */
static void
tcp_send_reset(
	const struct tcp_segment_addresses *addresses,
	const struct tcp_wire *segment,
	size_t payload_length)
{
	struct net_route route;
	struct net_device *device;
	struct packet_buf *packet;
	struct tcp_wire *tcp;
	uint32_t sequence;
	uint32_t acknowledgement;
	uint16_t checksum;
	uint8_t flags;
	int error;

	/* Never answers a reset. */
	if ((segment->flags & TCP_RST) != 0)
		return;

	/*
	 * An acknowledging segment is answered from the sequence it expects;
	 * any other is acknowledged past its payload, SYN and FIN.
	 */
	sequence = 0;
	acknowledgement = 0;
	flags = TCP_RST;
	if ((segment->flags & TCP_ACK) != 0) {
		sequence = wire_get32(segment->acknowledgement);
	} else {
		acknowledgement = wire_get32(segment->sequence) + (uint32_t)payload_length;
		if ((segment->flags & TCP_SYN) != 0)
			acknowledgement++;
		if ((segment->flags & TCP_FIN) != 0)
			acknowledgement++;
		flags |= TCP_ACK;
	}

	/* Builds the reset. */
	packet = packet_buf_alloc(PACKET_BUF_DEFAULT_HEADROOM);
	if (packet == NULL)
		return;

	tcp = packet_buf_append(packet, sizeof(*tcp));
	if (tcp == NULL) {
		packet_buf_free(packet);
		return;
	}

	kern_memset(tcp, 0, sizeof(*tcp));
	wire_put16(tcp->source, wire_get16(segment->destination));
	wire_put16(tcp->destination, wire_get16(segment->source));
	wire_put32(tcp->sequence, sequence);
	wire_put32(tcp->acknowledgement, acknowledgement);
	tcp->data_offset = 5U << 4;
	tcp->flags = flags;

	/* An IPv6 segment is answered over IPv6. */
	if (addresses->family == AF_INET6) {
		tcp_send_reset6(addresses, packet);
		return;
	}

	/*
	 * Finds the interface the peer is reached through, the one that holds
	 * the address the segment came to when it has a route to the peer.
	 */
	error = route_lookup_source_ref(addresses->source, addresses->destination, &route);
	if (error != 0) {
		packet_buf_free(packet);
		return;
	}

	device = route.device;
	route.device = NULL;
	route_release(&route);
	if (device == NULL) {
		packet_buf_free(packet);
		return;
	}

	/*
	 * Sends it from the address the segment came to, which the checksum
	 * covers; a reset that is lost is sent again for the next segment.
	 */
	checksum = net_checksum_pseudo(addresses->destination, addresses->source, IPPROTO_TCP,
	    packet->data, packet->length);
	wire_put16(tcp->checksum, checksum);
	(void)ipv4_output_from(device, addresses->source, IPPROTO_TCP, addresses->destination, packet);
	net_device_release(device);
}

/*
 * Sends a built reset over IPv6, from the address the segment came to, out
 * of the interface it came in on for a link-local peer.  The packet is
 * consumed.
 */
static void
tcp_send_reset6(
	const struct tcp_segment_addresses *addresses,
	struct packet_buf *packet)
{
	struct net_device *device;
	struct tcp_wire *tcp;
	uint16_t checksum;
	int linklocal;

	/* The interface of a link-local peer. */
	device = NULL;
	linklocal = in6_is_linklocal(&addresses->source6);
	if (linklocal) {
		device = net_device_find_by_index_ref(addresses->ifindex);
		if (device == NULL) {
			packet_buf_free(packet);
			return;
		}
	}

	/* Sends it; a reset that is lost is sent again for the next segment. */
	tcp = (struct tcp_wire *)packet->data;
	checksum = net_checksum_pseudo6(addresses->destination6.s6_addr, addresses->source6.s6_addr, IPPROTO_TCP,
	    packet->data, packet->length);
	wire_put16(tcp->checksum, checksum);
	(void)ipv6_output(device, &addresses->destination6, &addresses->source6, IPPROTO_TCP, 0U, packet);
	if (device != NULL)
		net_device_release(device);
}

/*
 * Keeps a payload that came ahead of receive_next (its header pulled off)
 * in the connection's reorder queue, in sequence order, when it lies
 * within the window and the queue has room (a full queue gives up its
 * farthest segment for a nearer one).  A segment already kept, or none
 * kept, leaves *packet for the caller to free; a kept one is taken.
 */
static void
tcp_reorder_keep(
	struct tcp_endpoint *endpoint,
	struct packet_buf **packet,
	uint32_t sequence)
{
	struct tcp_socket *tcp = &endpoint->tcp;
	struct packet_buf *dropped;
	unsigned long irq;
	uint32_t length;
	uint32_t window;
	uint32_t offset;
	uint32_t held;
	unsigned index;
	unsigned place;
	int before;

	/* The payload's place: within the window this end last advertised. */
	length = (uint32_t)(*packet)->length;
	if (length == 0U)
		return;
	dropped = NULL;
	irq = spin_lock_irqsave(&tcp->inet.socket.lock);

	window = tcp->advertised_window;
	if (window < TCP_RECEIVE_MSS)
		window = TCP_RECEIVE_MSS;
	offset = sequence - tcp->receive_next;
	if (offset == 0U || offset >= window || length > window - offset) {
		spin_unlock_irqrestore(&tcp->inet.socket.lock, irq);
		return;
	}

	/* Its place in the order (a segment of the same start is kept already). */
	for (place = 0; place < tcp->reorder_count; place++) {
		if (tcp->reorder_sequence[place] == sequence) {
			/* Reported once as a duplicate (D-SACK, RFC 2883 section 4). */
			if (tcp->sack_on != 0) {
				held = tcp->reorder_length[place];

				/* The duplicate covers the shorter of the two copies. */
				if (held > length)
					held = length;

				/* Records the range for the next acknowledgement, and makes this segment the block reported first. */
				tcp->dsack_start = sequence;
				tcp->dsack_end = sequence + held;
				tcp->dsack_pending = 1;
				tcp->sack_recent = sequence;
				tcp->sack_recent_set = 1;
			}

			spin_unlock_irqrestore(&tcp->inet.socket.lock, irq);
			return;
		}

		/* The first one after it, compared modulo 2^32. */
		before = tcp_sequence_before(sequence, tcp->reorder_sequence[place]);
		if (before)
			break;
	}

	/*
	 * A full queue: the farthest goes for a nearer one, or the new one is
	 * not kept.  With SACK none that a block may have reported goes (that
	 * would renege, RFC 2018 section 8): the new one is not kept, and the
	 * peer, which knows the gaps, sends the nearer ones again.
	 */
	if (tcp->reorder_count >= TCP_REORDER_LIMIT) {
		if (place >= tcp->reorder_count || tcp->sack_on != 0) {
			spin_unlock_irqrestore(&tcp->inet.socket.lock, irq);
			return;
		}

		/* The farthest taken out. */
		tcp->reorder_count--;
		dropped = tcp->reorder[tcp->reorder_count];
		tcp->reorder[tcp->reorder_count] = NULL;
	}

	/* Kept in its place. */
	for (index = tcp->reorder_count; index > place; index--) {
		tcp->reorder[index] = tcp->reorder[index - 1U];
		tcp->reorder_sequence[index] = tcp->reorder_sequence[index - 1U];
		tcp->reorder_length[index] = tcp->reorder_length[index - 1U];
	}

	/* Into the place made. */
	tcp->reorder[place] = *packet;
	tcp->reorder_sequence[place] = sequence;
	tcp->reorder_length[place] = length;
	tcp->reorder_count++;
	tcp->counters.out_of_order_kept++;
	*packet = NULL;

	/* The block an acknowledgement reports first is the one this joins. */
	tcp->sack_recent = sequence;
	tcp->sack_recent_set = 1;

	spin_unlock_irqrestore(&tcp->inet.socket.lock, irq);

	/* Succeeded: the farthest one given up, when one was. */
	if (dropped != NULL)
		packet_buf_free(dropped);
}

/*
 * Moves the kept segments that now follow receive_next into the receive
 * queue, a part already taken cut off, and moves receive_next past them;
 * those wholly taken already are freed.  With discard (the read side shut
 * down) they are taken and freed.  Stops at the next gap, or at a segment
 * the queue has no room for (freed: the peer sends it again).
 */
static void
tcp_reorder_drain(
	struct tcp_endpoint *endpoint,
	int discard,
	uint64_t now)
{
	struct tcp_socket *tcp = &endpoint->tcp;
	struct packet_buf *packet;
	unsigned long irq;
	uint32_t sequence;
	uint32_t length;
	uint32_t taken;
	unsigned index;
	void *pulled;
	int reaches;
	int error;

	/* Each kept segment at the front, while it reaches receive_next. */
	for (;;) {
		irq = spin_lock_irqsave(&tcp->inet.socket.lock);

		if (tcp->reorder_count == 0U) {
			spin_unlock_irqrestore(&tcp->inet.socket.lock, irq);
			return;
		}

		/* The front one still lies after receive_next, compared modulo 2^32: the gap is open. */
		reaches = tcp_sequence_at_or_before(tcp->reorder_sequence[0], tcp->receive_next);
		if (!reaches) {
			spin_unlock_irqrestore(&tcp->inet.socket.lock, irq);
			return;
		}

		/* The front one taken out, and how much of it was taken already. */
		packet = tcp->reorder[0];
		sequence = tcp->reorder_sequence[0];
		length = tcp->reorder_length[0];
		for (index = 1; index < tcp->reorder_count; index++) {
			tcp->reorder[index - 1U] = tcp->reorder[index];
			tcp->reorder_sequence[index - 1U] = tcp->reorder_sequence[index];
			tcp->reorder_length[index - 1U] = tcp->reorder_length[index];
		}

		/* The queue one shorter. */
		tcp->reorder_count--;
		tcp->reorder[tcp->reorder_count] = NULL;
		taken = tcp->receive_next - sequence;

		spin_unlock_irqrestore(&tcp->inet.socket.lock, irq);

		/* Wholly taken already, or not wanted: freed. */
		if (taken >= length || discard) {
			if (discard && taken < length) {
				irq = spin_lock_irqsave(&tcp->inet.socket.lock);
				if (tcp->receive_next == sequence + taken)
					tcp->receive_next = sequence + length;
				spin_unlock_irqrestore(&tcp->inet.socket.lock, irq);
			}

			/* Freed. */
			packet_buf_free(packet);
			continue;
		}

		/* The part taken already cut off. */
		if (taken != 0U) {
			pulled = packet_buf_pull(packet, taken);
			if (pulled == NULL) {
				packet_buf_free(packet);
				return;
			}
		}

		/*
		 * The rest queued, receive_next past it in the same hold of the
		 * lock (a queue without room frees it: the peer sends it again).
		 */
		error = socket_enqueue_stream_advance(&tcp->inet.socket, packet, &tcp->receive_next);
		if (error != 0)
			return;

		/* Succeeded for this one: counted. */
		irq = spin_lock_irqsave(&tcp->inet.socket.lock);

		tcp->counters.data_bytes_in += length - taken;
		tcp->last_data_in_ticks = now;

		spin_unlock_irqrestore(&tcp->inet.socket.lock, irq);
	}
}

/* Frees the segments a closing connection kept ahead of a gap. */
static void
tcp_reorder_free(
	struct tcp_endpoint *endpoint)
{
	unsigned index;

	/* Each one kept. */
	for (index = 0; index < endpoint->tcp.reorder_count; index++) {
		packet_buf_free(endpoint->tcp.reorder[index]);
		endpoint->tcp.reorder[index] = NULL;
	}

	/* None kept now. */
	endpoint->tcp.reorder_count = 0;
}

/*
 * Finds the SACK option among a segment's options (RFC 2018 section 3):
 * its first block, with *blocks set to how many it carries, or NULL when
 * the segment carries none.
 */
static const uint8_t *
tcp_sack_option(
	const struct tcp_wire *tcp,
	size_t header_length,
	unsigned *blocks)
{
	const uint8_t *options;
	size_t length;
	size_t at;
	uint8_t kind;
	uint8_t size;

	/* The options between the fixed header and the data. */
	options = (const uint8_t *)(tcp + 1);
	length = header_length - sizeof(*tcp);
	*blocks = 0;

	/* Walks the options to the SACK option. */
	at = 0;
	while (at < length) {
		kind = options[at];

		/* The end of the options. */
		if (kind == TCP_OPTION_END)
			break;

		/* A padding byte is a single byte long. */
		if (kind == TCP_OPTION_NOP) {
			at++;
			continue;
		}

		/* An option with a length: one that does not fit ends the list. */
		if (at + 1U >= length)
			break;

		/* Reads the option's length. */
		size = options[at + 1U];

		/* A length too short or running past the options ends the list. */
		if (size < 2U || at + size > length)
			break;

		/* The SACK option: kind 5, two bytes and eight a block. */
		if (kind == TCP_OPTION_SACK &&
		    size >= 10U &&
		    (size - 2U) % 8U == 0) {
			*blocks = (size - 2U) / 8U;
			return options + at + 2U;
		}

		/* Any other option is skipped by its length. */
		at += size;
	}

	/* Reports a segment without the option. */
	return NULL;
}

/*
 * Tests whether a segment's first SACK block is a D-SACK (RFC 2883 section
 * 4: it lies at or below the acknowledgement) that reports start to end
 * received twice.
 */
static int
tcp_dsack_covers(
	const struct tcp_wire *tcp,
	size_t header_length,
	uint32_t acknowledgement,
	uint32_t start,
	uint32_t end)
{
	const uint8_t *block;
	unsigned blocks;
	uint32_t left;
	uint32_t right;
	int below;
	int covers;

	/* Nothing sent again reports nothing. */
	if (start == end)
		return 0;

	/* The first block, if any. */
	block = tcp_sack_option(tcp, header_length, &blocks);
	if (block == NULL)
		return 0;
	left = wire_get32(block);
	right = wire_get32(block + 4U);

	/* A D-SACK lies at or below the acknowledgement. */
	below = tcp_sequence_at_or_before(right, acknowledgement);
	if (!below)
		return 0;

	/* It reports the range when it starts at or before it. */
	covers = tcp_sequence_at_or_before(left, start);
	if (!covers)
		return 0;

	/* And ends at or after it. */
	covers = tcp_sequence_at_or_before(end, right);
	if (!covers)
		return 0;

	/* Succeeded: the peer had the data twice. */
	return 1;
}

/*
 * Tests whether a connection may probe its tail (RFC 8985 section 7.2):
 * data in flight on an open connection, a round trip measured, no loss
 * being recovered, no timeout backed off or immediate resend pending, the
 * window not being probed, and no probe outstanding.  The caller holds the
 * socket lock.
 */
static int
tcp_tlp_eligible_locked(
	const struct tcp_endpoint *endpoint)
{
	unsigned sent;

	/* Something must be in flight. */
	sent = tcp_sent_count_locked(endpoint);
	if (sent == 0)
		return 0;

	/* Only a connection that moves data. */
	if (endpoint->tcp.state != TCP_ESTABLISHED &&
	    endpoint->tcp.state != TCP_CLOSE_WAIT)
		return 0;

	/* The probe's timeout is made of the round trip. */
	if (endpoint->tcp.rtt_samples == 0)
		return 0;

	/* A recovery or a timeout already deals with the loss. */
	if (endpoint->tcp.recovery != 0)
		return 0;
	if (endpoint->tcp.rto_backoff != 0)
		return 0;
	if (endpoint->tcp.retransmit_immediate != 0)
		return 0;

	/* The persist timer probes a closed window instead. */
	if (endpoint->tcp.persist != 0)
		return 0;

	/* One probe at a time, until its outcome is known. */
	if (endpoint->tcp.tlp_out != 0)
		return 0;

	/* Succeeded: the tail may be probed. */
	return 1;
}

/*
 * Times the tail loss probe from now (RFC 8985 section 7.2): twice the
 * smoothed round trip, with the delayed acknowledgement's allowance for a
 * single segment in flight, or none when the timeout comes first.  The
 * caller holds the socket lock.
 */
static void
tcp_tlp_arm_locked(
	struct tcp_endpoint *endpoint,
	uint64_t now)
{
	uint64_t timeout_us;
	uint64_t timeout;
	unsigned sent;
	int eligible;

	/* RACK's reordering timer, while it is armed, comes first (RFC 8985 section 7.2). */
	if (endpoint->tcp.loss_timer == TCP_LOSS_TIMER_RACK)
		return;

	/* No probe unless it may go; a probe timed afresh has not been refused. */
	endpoint->tcp.loss_deadline = 0;
	endpoint->tcp.loss_timer = TCP_LOSS_TIMER_NONE;
	endpoint->tcp.tlp_refused = 0;
	eligible = tcp_tlp_eligible_locked(endpoint);
	if (!eligible)
		return;

	/* Twice the round trip, and the allowance for a lone segment or the floor. */
	sent = tcp_sent_count_locked(endpoint);
	timeout_us = 2ULL * endpoint->tcp.srtt_us;
	if (sent == 1U)
		timeout_us += TCP_TLP_DELAYED_ACK_US;
	else
		timeout_us += TCP_TLP_FLOOR_US;
	timeout = kern_us_to_ticks(timeout_us);

	/* A timeout that comes first makes the probe needless. */
	if (now + timeout >= endpoint->tcp.retransmit_deadline)
		return;

	/* The probe's deadline. */
	endpoint->tcp.loss_deadline = now + timeout;
	endpoint->tcp.loss_timer = TCP_LOSS_TIMER_TLP;
}

/*
 * Times a tail loss probe the device or the pool refused to be sent
 * again soon, as the timeout's refused resend is: after the refusal's own
 * delay, and after the longer one when the probe before it was refused
 * too.  Nothing is armed when another timer already is, when the probe
 * may no longer go, or when the timeout comes first.  The probe's
 * sending marks stay as the first take made them: what it costs is one
 * round-trip sample.  The caller holds the socket lock and has put
 * tlp_out back to 0.
 */
static void
tcp_tlp_retry_locked(
	struct tcp_endpoint *endpoint,
	enum tcp_refusal refusal,
	uint64_t now)
{
	uint64_t delay;
	int eligible;

	/* A timer set while the lock was released (RACK's, or a probe timed afresh) is the one to wait for. */
	if (endpoint->tcp.loss_timer != TCP_LOSS_TIMER_NONE)
		return;

	/* The probe may no longer go. */
	eligible = tcp_tlp_eligible_locked(endpoint);
	if (!eligible)
		return;

	/* Soon, and not as often once the probe before it was refused as well. */
	delay = tcp_refusal_delay(refusal);
	if (endpoint->tcp.tlp_refused != 0)
		delay = tcp_refusal_delay(TCP_REFUSAL_WAIT);

	/* A timeout that comes first makes the probe needless. */
	if (now + delay >= endpoint->tcp.retransmit_deadline)
		return;

	/* The probe's deadline. */
	endpoint->tcp.loss_deadline = now + delay;
	endpoint->tcp.loss_timer = TCP_LOSS_TIMER_TLP;
	endpoint->tcp.tlp_refused = 1;
}

/*
 * Takes a due tail loss probe (RFC 8985 section 7.3): copies the last
 * segment sent into payload and reports its sequence number, flags and
 * length to send again, and notes the probe as outstanding.  Reports 0
 * when no probe is due or it may no longer go.  The caller holds the
 * socket lock and sends the segment after dropping it.
 */
static int
tcp_tlp_take_locked(
	struct tcp_endpoint *endpoint,
	uint64_t now,
	uint8_t *payload,
	uint32_t *sequence,
	uint8_t *flags,
	size_t *length)
{
	struct tcp_pending *last;
	uint32_t skip;
	uint32_t mss;
	unsigned sent;
	int eligible;
	int before;

	/* Only a probe whose deadline has come. */
	if (endpoint->tcp.loss_timer != TCP_LOSS_TIMER_TLP)
		return 0;

	/* Only a probe whose deadline has come. */
	if (endpoint->tcp.loss_deadline == 0 || endpoint->tcp.loss_deadline > now)
		return 0;

	/* The probe's timer is spent. */
	endpoint->tcp.loss_deadline = 0;
	endpoint->tcp.loss_timer = TCP_LOSS_TIMER_NONE;

	/* It may no longer go, or the timeout is due itself. */
	eligible = tcp_tlp_eligible_locked(endpoint);
	if (!eligible)
		return 0;
	if (endpoint->tcp.retransmit_deadline <= now)
		return 0;

	/* The last segment sent. */
	sent = tcp_sent_count_locked(endpoint);
	last = &endpoint->tcp.send_queue[tcp_send_slot(endpoint, sent - 1U)];
	if (last->length > TCP_SEGMENT_MAX_JUMBO || last->packet == NULL)
		return 0;

	/* Its part the peer has not acknowledged (the oldest may be cut). */
	skip = 0;
	before = tcp_sequence_before(last->sequence, endpoint->tcp.send_unacknowledged);
	if (last->length != 0 && before) {
		skip = endpoint->tcp.send_unacknowledged - last->sequence;
		if (skip >= last->length)
			skip = 0;
	}

	/* One segment, the last the connection's size holds, as the probe is one (Linux's tcp_send_loss_probe). */
	mss = tcp_segment_size_locked(endpoint);
	if (last->length - skip > mss)
		skip = last->length - mss;

	/* The segment to send again. */
	if (last->length != 0)
		kern_memcpy(payload, last->packet->storage + last->payload_offset + skip, last->length - skip);
	*sequence = last->sequence + skip;
	*flags = last->flags;
	*length = last->length - skip;

	/* A segment sent again gives no round-trip sample (Karn); this is its latest sending. */
	last->retransmitted = 1;
	last->sent_us = tcp_now_us();
	last->tx_order = ++endpoint->tcp.send_order;
	tcp_rate_sent_locked(endpoint, last);

	/* The probe is out until an acknowledgement tells what became of it. */
	endpoint->tcp.tlp_out = 1;
	endpoint->tcp.tlp_high = tcp_sent_end_locked(endpoint);
	endpoint->tcp.tlp_start = last->sequence + skip;
	endpoint->tcp.tlp_end = last->sequence + last->length;

	/* Succeeded: the probe is to be sent. */
	return 1;
}

/*
 * Learns from an acknowledgement what became of an outstanding tail loss
 * probe (RFC 8985 section 7.4, as Linux's tcp_process_tlp_ack): a D-SACK
 * of what it sent, or a pure duplicate at the end of what was sent, says
 * the peer had both and nothing was lost; an acknowledgement beyond that
 * end without either says the probe repaired a loss, which the congestion
 * window answers once.  The caller holds the socket lock.
 */
static void
tcp_tlp_ack_locked(
	struct tcp_endpoint *endpoint,
	uint32_t acknowledgement,
	uint32_t previous_unacknowledged,
	int sack_new,
	int dsack)
{
	int short_of;
	int beyond;

	/* The peer had the segment twice: no loss. */
	if (dsack) {
		endpoint->tcp.tlp_out = 0;
		return;
	}

	/* Short of what was sent when the probe went: nothing known yet. */
	short_of = tcp_sequence_before(acknowledgement, endpoint->tcp.tlp_high);
	if (short_of)
		return;

	/* Beyond it with no D-SACK: the probe repaired a loss. */
	beyond = tcp_sequence_before(endpoint->tcp.tlp_high, acknowledgement);
	if (beyond) {
		endpoint->tcp.tlp_out = 0;
		endpoint->tcp.counters.tlp_repairs++;
		if (endpoint->tcp.recovery == 0)
			tcp_tlp_reduce_locked(endpoint);
		return;
	}

	/* A pure duplicate at its end: the peer had both. */
	if (acknowledgement == previous_unacknowledged && sack_new <= 0)
		endpoint->tcp.tlp_out = 0;
}

/*
 * Answers a loss a tail loss probe repaired (RFC 8985 section 7.4.2): the
 * window is cut once as for a fast retransmit, from the window itself (as
 * Linux's CWR does) since what is in flight after the tail is little.  The
 * caller holds the socket lock.
 */
static void
tcp_tlp_reduce_locked(
	struct tcp_endpoint *endpoint)
{
	uint32_t mss;
	uint32_t threshold;

	/* A connection not yet sending has no window to cut. */
	if (endpoint->tcp.cwnd == 0)
		return;
	mss = tcp_segment_size_locked(endpoint);

	/* CUBIC cuts its own way. */
	if (endpoint->tcp.cc == TCP_CC_CUBIC) {
		tcp_cubic_loss_locked(endpoint, endpoint->tcp.cwnd, 0);
		tcp_cwnd_usage_reset_locked(endpoint);
		return;
	}

	/* Reno's: half of the window, at least two segments. */
	threshold = endpoint->tcp.cwnd / 2U;
	if (threshold < 2U * mss)
		threshold = 2U * mss;
	endpoint->tcp.ssthresh = threshold;
	endpoint->tcp.cwnd = threshold;
	endpoint->tcp.cwnd_acked = 0;
	tcp_cwnd_usage_reset_locked(endpoint);
}

/*
 * Reads the TCP clock: the monotonic time in microseconds, modulo 2^32,
 * from the clock's counter (finer than the scheduler's millisecond tick).
 * Times on it are compared by their difference, which is right while they
 * are less than 71 minutes apart.
 */
static uint32_t
tcp_now_us(
	void)
{
	uint64_t microseconds;

	/* The whole clock, cut to its low 32 bits. */
	microseconds = tcp_now_us64();
	return (uint32_t)microseconds;
}

/*
 * Reads the TCP clock whole: the monotonic time in microseconds, which
 * BBR's model counts in.
 */
static uint64_t
tcp_now_us64(
	void)
{
	struct timespec now;
	uint64_t microseconds;
	int error;

	/* The monotonic time; without it, the tick in microseconds. */
	error = kern_clock_gettime(CLOCK_MONOTONIC, &now);
	if (error != 0) {
		microseconds = kern_ticks_to_us(sched_ticks());
		return microseconds;
	}

	/* Succeeded: the time in microseconds. */
	microseconds = (uint64_t)now.tv_sec * 1000000ULL + (uint64_t)now.tv_nsec / 1000U;
	return microseconds;
}

/*
 * Reads the clock of the timestamps this end sends (RFC 7323 section 5.4):
 * the monotonic time in milliseconds, modulo 2^32.
 */
static uint32_t
tcp_now_ms(
	void)
{
	struct timespec now;
	uint64_t milliseconds;
	int error;

	/* The monotonic time; without it, the tick in milliseconds. */
	error = kern_clock_gettime(CLOCK_MONOTONIC, &now);
	if (error != 0) {
		milliseconds = kern_ticks_to_us(sched_ticks()) / 1000U;
		return (uint32_t)milliseconds;
	}

	/* Succeeded: the time in milliseconds. */
	milliseconds = (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
	return (uint32_t)milliseconds;
}

/*
 * Tests whether a segment's first SACK block is a D-SACK of the kind that
 * lies at or below the acknowledgement (RFC 2883 section 4): the peer
 * reports data it received twice.
 */
static int
tcp_dsack_present(
	const struct tcp_wire *tcp,
	size_t header_length,
	uint32_t acknowledgement,
	uint32_t *end)
{
	const uint8_t *block;
	unsigned blocks;
	uint32_t left;
	uint32_t right;
	int empty;
	int below;

	/* The first block, if any. */
	block = tcp_sack_option(tcp, header_length, &blocks);
	if (block == NULL)
		return 0;

	/* Reads the first block's edges. */
	left = wire_get32(block);
	right = wire_get32(block + 4U);

	/* A block whose edges are out of order says nothing. */
	empty = tcp_sequence_at_or_before(right, left);
	if (empty)
		return 0;

	/* It lies at or below the acknowledgement. */
	below = tcp_sequence_at_or_before(right, acknowledgement);
	if (!below)
		return 0;

	/* Succeeded: a D-SACK, ending at right. */
	*end = right;
	return 1;
}

#if CONFIG_TCP_TEST_LOSS
/*
 * Gives the test kernel's loss rule and what it has counted and dropped
 * (net.tcp.test_loss).
 */
void
tcp_test_loss_get(
	struct tcp_test_loss *rule)
{
	unsigned long irq;

	/* A copy of the rule as it stands. */
	irq = spin_lock_irqsave(&tcp_test_loss_lock);

	*rule = tcp_test_loss_rule;

	spin_unlock_irqrestore(&tcp_test_loss_lock, irq);
	rule->version = TCP_TEST_LOSS_VERSION;
}

/*
 * Sets the test kernel's loss rule (net.tcp.test_loss), its counts started
 * over.  Reports EINVAL for a rule of another version or with an unknown
 * direction or pattern.
 */
int
tcp_test_loss_set(
	const struct tcp_test_loss *rule)
{
	unsigned long irq;

	/* Refuses a rule this kernel does not know. */
	if (rule->version != TCP_TEST_LOSS_VERSION)
		return EINVAL;

	/* Refuses a direction this kernel does not know. */
	if (rule->direction > TCP_TEST_LOSS_IN)
		return EINVAL;

	/* Refuses a pattern this kernel does not know. */
	if (rule->pattern > TCP_TEST_LOSS_RUN)
		return EINVAL;

	/* Takes it, counting from nothing. */
	irq = spin_lock_irqsave(&tcp_test_loss_lock);

	tcp_test_loss_rule = *rule;
	tcp_test_loss_rule.seen = 0;
	tcp_test_loss_rule.dropped = 0;
	tcp_test_loss_tail_set = 0;

	spin_unlock_irqrestore(&tcp_test_loss_lock, irq);

	/* Succeeded: the rule is in force. */
	return 0;
}

/*
 * Decides whether the test kernel loses a segment going out: a data
 * segment of a connection the rule names, by its pattern.  A flight's
 * tail is a data segment without FIN that ends at the most ever sent with
 * nothing queued behind it; a resend of the tail last dropped goes.  The
 * connection's fields are read without its lock, which is enough for a
 * test.
 */
static int
tcp_test_loss_out(
	const struct tcp_endpoint *endpoint,
	uint32_t sequence,
	uint8_t flags,
	size_t length)
{
	unsigned long irq;
	int matches;
	int drop;

	/* Only data. */
	if (length == 0)
		return 0;

	/* Decides under the rule's lock whether the segment is lost. */
	irq = spin_lock_irqsave(&tcp_test_loss_lock);

	/* Only going out, and for a connection the rule names. */
	drop = 0;
	matches = 0;
	if (tcp_test_loss_rule.direction == TCP_TEST_LOSS_OUT)
		matches = tcp_test_loss_matches_locked(endpoint->tcp.inet.remote_port);

	/* A flight's tail, the first time it goes. */
	if (matches && tcp_test_loss_rule.pattern == TCP_TEST_LOSS_TAIL) {
		if ((flags & TCP_FIN) != 0 ||
		    endpoint->tcp.send_unsent != 0 ||
		    sequence + (uint32_t)length != endpoint->tcp.send_max)
			matches = 0;
		else if (tcp_test_loss_tail_set && sequence == tcp_test_loss_tail_sequence)
			matches = 0;
	}

	/* Counted, and dropped when the pattern says so. */
	if (matches)
		drop = tcp_test_loss_take_locked();

	/* A tail rule remembers the sequence it dropped. */
	if (drop && tcp_test_loss_rule.pattern == TCP_TEST_LOSS_TAIL) {
		tcp_test_loss_tail_sequence = sequence;
		tcp_test_loss_tail_set = 1;
	}

	spin_unlock_irqrestore(&tcp_test_loss_lock, irq);

	/* Reports the decision. */
	return drop;
}

/*
 * Decides whether the test kernel loses a segment coming in: a pure
 * acknowledgement (no data, SYN, FIN or RST) of a connection the rule
 * names, by its pattern.
 */
static int
tcp_test_loss_in(
	uint16_t source_port,
	uint8_t flags,
	size_t payload_length)
{
	unsigned long irq;
	int matches;
	int drop;

	/* Only pure acknowledgements. */
	if (payload_length != 0)
		return 0;

	/* No SYN, FIN or RST. */
	if ((flags & (TCP_SYN | TCP_FIN | TCP_RST)) != 0)
		return 0;

	/* An acknowledgement. */
	if ((flags & TCP_ACK) == 0)
		return 0;

	/* Decides under the rule's lock whether the segment is lost. */
	irq = spin_lock_irqsave(&tcp_test_loss_lock);

	/* Only coming in, from the port the rule names. */
	drop = 0;
	matches = 0;
	if (tcp_test_loss_rule.direction == TCP_TEST_LOSS_IN)
		matches = tcp_test_loss_matches_locked(source_port);

	/* Takes the decision for a segment that matches. */
	if (matches)
		drop = tcp_test_loss_take_locked();

	spin_unlock_irqrestore(&tcp_test_loss_lock, irq);

	/* Reports the decision. */
	return drop;
}

/*
 * Tests whether the loss rule names a connection by the peer's port (the
 * port data goes to, or acknowledgements come from); the caller holds
 * tcp_test_loss_lock.
 */
static int
tcp_test_loss_matches_locked(
	uint16_t remote_port)
{
	/* No port names every connection. */
	if (tcp_test_loss_rule.port == 0)
		return 1;

	/* The peer's port names it. */
	if (tcp_test_loss_rule.port == remote_port)
		return 1;

	/* Another connection. */
	return 0;
}

/*
 * Counts a segment the rule names and decides by the pattern whether it is
 * lost: every Nth (every and tail), or count in a row from the start-th
 * (run); count bounds the drops of the other two.  The caller holds
 * tcp_test_loss_lock.
 */
static int
tcp_test_loss_take_locked(void)
{
	uint64_t seen;
	uint64_t every;
	uint64_t start;
	uint64_t count;

	/* One more seen. */
	tcp_test_loss_rule.seen++;
	seen = tcp_test_loss_rule.seen;
	every = tcp_test_loss_rule.every;
	start = tcp_test_loss_rule.start;
	count = tcp_test_loss_rule.count;

	/* A run: count segments in a row from the start-th. */
	if (tcp_test_loss_rule.pattern == TCP_TEST_LOSS_RUN) {
		if (seen < start || seen >= start + count)
			return 0;

		/* Counts the segment this run drops. */
		tcp_test_loss_rule.dropped++;
		return 1;
	}

	/* Every Nth (1 or 0: each), no more than count of them. */
	if (count != 0 && tcp_test_loss_rule.dropped >= count)
		return 0;

	/* Only every Nth one. */
	if (every > 1U && seen % every != 0U)
		return 0;

	/* Succeeded: this one is lost. */
	tcp_test_loss_rule.dropped++;
	return 1;
}
#endif

/*
 * Reports one of TCP's switches (net.tcp.rack and the like) by its sysctl
 * number (NET_TCP_*).  Reports ENOENT for a number that names none.
 */
int
tcp_switch_get(
	unsigned name,
	unsigned *value)
{
	/* RACK. */
	if (name == NET_TCP_RACK) {
		*value = tcp_rack_enabled;
		return 0;
	}

	/* F-RTO. */
	if (name == NET_TCP_FRTO) {
		*value = tcp_frto_enabled;
		return 0;
	}

	/* The restart after idle. */
	if (name == NET_TCP_SLOW_START_AFTER_IDLE) {
		*value = tcp_idle_restart_enabled;
		return 0;
	}

	/* Pacing. */
	if (name == NET_TCP_PACING) {
		*value = tcp_pacing_enabled;
		return 0;
	}

	/* HyStart++. */
	if (name == NET_TCP_HYSTART) {
		*value = tcp_hystart_enabled;
		return 0;
	}

	/* The timestamps option. */
	if (name == NET_TCP_TIMESTAMPS) {
		*value = tcp_timestamps_enabled;
		return 0;
	}

	/* IPv4's path MTU discovery. */
	if (name == NET_TCP_PMTUD) {
		*value = tcp_pmtud_enabled;
		return 0;
	}

	/* The black hole fallback. */
	if (name == NET_TCP_PMTUD_BLACKHOLE) {
		*value = tcp_pmtud_blackhole_enabled;
		return 0;
	}

	/* ECN. */
	if (name == NET_TCP_ECN) {
		*value = tcp_ecn_mode;
		return 0;
	}

	/* SYN cookies. */
	if (name == NET_TCP_SYNCOOKIES) {
		*value = tcp_syncookies_mode;
		return 0;
	}

	/* Fast Open's sides. */
	if (name == NET_TCP_FASTOPEN) {
		*value = tcp_fastopen_mode;
		return 0;
	}

	/* No such switch. */
	return ENOENT;
}

/*
 * Sets one of TCP's switches; a value other than 0 or 1 is refused with
 * EINVAL, and for net.tcp.ecn one past TCP_ECN_ACCURATE_ACCEPT, for
 * net.tcp.syncookies one past TCP_SYNCOOKIES_ALWAYS, for net.tcp.fastopen
 * a bit other than the two sides'.  Connections take it from their next
 * decision on (net.tcp.ecn from the next that opens).
 */
int
tcp_switch_set(
	unsigned name,
	unsigned value)
{
	/* ECN, of its five values. */
	if (name == NET_TCP_ECN) {
		if (value > TCP_ECN_ACCURATE_ACCEPT)
			return EINVAL;

		/* Takes the ECN mode. */
		tcp_ecn_mode = value;
		return 0;
	}

	/* SYN cookies, of their three values. */
	if (name == NET_TCP_SYNCOOKIES) {
		if (value > TCP_SYNCOOKIES_ALWAYS)
			return EINVAL;

		/* Takes the SYN cookie mode. */
		tcp_syncookies_mode = value;
		return 0;
	}

	/* Fast Open, of its two bits. */
	if (name == NET_TCP_FASTOPEN) {
		if ((value & ~(TCP_FASTOPEN_CLIENT | TCP_FASTOPEN_SERVER)) != 0)
			return EINVAL;

		/* Takes the Fast Open mode. */
		tcp_fastopen_mode = value;
		return 0;
	}

	/* The others: only off or on. */
	if (value > 1U)
		return EINVAL;

	/* RACK. */
	if (name == NET_TCP_RACK) {
		tcp_rack_enabled = value;
		return 0;
	}

	/* F-RTO. */
	if (name == NET_TCP_FRTO) {
		tcp_frto_enabled = value;
		return 0;
	}

	/* The restart after idle. */
	if (name == NET_TCP_SLOW_START_AFTER_IDLE) {
		tcp_idle_restart_enabled = value;
		return 0;
	}

	/* Pacing. */
	if (name == NET_TCP_PACING) {
		tcp_pacing_enabled = value;
		return 0;
	}

	/* HyStart++. */
	if (name == NET_TCP_HYSTART) {
		tcp_hystart_enabled = value;
		return 0;
	}

	/* The timestamps option. */
	if (name == NET_TCP_TIMESTAMPS) {
		tcp_timestamps_enabled = value;
		return 0;
	}

	/* IPv4's path MTU discovery. */
	if (name == NET_TCP_PMTUD) {
		tcp_pmtud_enabled = value;
		return 0;
	}

	/* The black hole fallback. */
	if (name == NET_TCP_PMTUD_BLACKHOLE) {
		tcp_pmtud_blackhole_enabled = value;
		return 0;
	}

	/* No such switch. */
	return ENOENT;
}

/*
 * Starts a fast recovery (RFC 5681 section 3.2, RFC 6582, RFC 6675): the
 * window cut, a recovery up to what was sent, the resend marks cleared and
 * Limited Transmit ended; the oldest segment to go first when three
 * duplicates started it or the loss detection found it lost: with SACK as a
 * hole that the SACK resends send outside the window, ahead of the other
 * lost segments, else by the timer at once.  Three duplicates start it for
 * a peer without SACK, or with SACK when RACK is off; with SACK and RACK on
 * only RACK's lost marks do.  The caller holds the socket lock.
 */
static void
tcp_recovery_enter_locked(
	struct tcp_endpoint *endpoint,
	int duplicates)
{
	struct tcp_pending *oldest;
	uint32_t flight;
	unsigned sent;
	int resend_oldest;
	int hole;

	/* What the cut may be undone to (RFC 3708), and the flight PRR reduces from (RecoverFS); no ECN mark yet. */
	endpoint->tcp.undo_on = 1;
	endpoint->tcp.ecn_no_undo = 0;
	endpoint->tcp.undo_cwnd = endpoint->tcp.cwnd;
	endpoint->tcp.undo_ssthresh = endpoint->tcp.ssthresh;
	endpoint->tcp.undo_marker = endpoint->tcp.send_unacknowledged;
	endpoint->tcp.undo_resent = 0;
	endpoint->tcp.undo_retrans = 0;
	flight = tcp_sent_end_locked(endpoint) - endpoint->tcp.send_unacknowledged;

	/* With timestamps, the first resend's acknowledgement may show the cut needless (RFC 3522). */
	endpoint->tcp.eifel_state = TCP_EIFEL_NONE;
	if (endpoint->tcp.ts_on != 0)
		endpoint->tcp.eifel_state = TCP_EIFEL_ARMED;

	/* The window cut, and the recovery up to what was sent. */
	tcp_sack_clear_locked(endpoint, 0);
	tcp_cwnd_loss_locked(endpoint, 0, 0);

	/* With SACK, PRR spreads the cut over the recovery (RFC 6937); BBR sets its window itself. */
	endpoint->tcp.prr_on = 0;
	if (endpoint->tcp.sack_on != 0 && endpoint->tcp.cc != TCP_CC_BBR) {
		endpoint->tcp.prr_on = 1;
		endpoint->tcp.prr_recover_fs = flight;
		endpoint->tcp.prr_delivered = 0;
		endpoint->tcp.prr_out = 0;
		endpoint->tcp.prr_pipe = tcp_sack_pipe_locked(endpoint);

		/* Nothing is allowed yet: the PRR step of an acknowledgement allows it. */
		endpoint->tcp.cwnd = endpoint->tcp.prr_pipe;
	}

	/* The recovery ends when everything sent so far is acknowledged. */
	endpoint->tcp.recover = tcp_sent_end_locked(endpoint);
	endpoint->tcp.recovery = 1;
	endpoint->tcp.recovery_by_timeout = 0;
	endpoint->tcp.dupack_guard = 0;
	endpoint->tcp.limited_transmit = 0;

	/* The oldest goes first when it is the one lost. */
	resend_oldest = duplicates;
	sent = tcp_sent_count_locked(endpoint);
	oldest = NULL;
	if (sent != 0) {
		oldest = &endpoint->tcp.send_queue[endpoint->tcp.send_first];
		if (oldest->lost != 0)
			resend_oldest = 1;
	}

	/* With SACK a lost oldest segment with data is a hole, which the SACK resends send first, outside the window. */
	hole = 0;
	if (resend_oldest && endpoint->tcp.sack_on != 0 && sent != 0 && oldest->length != 0)
		hole = 1;

	/* Marks the hole; without SACK, or for a FIN alone, the timer sends it at once rather than later. */
	if (hole) {
		oldest->lost = 1;
	} else if (resend_oldest) {
		endpoint->tcp.retransmit_deadline = sched_ticks();
		endpoint->tcp.retransmit_immediate = TCP_IMMEDIATE_LOSS;
		endpoint->tcp.counters.immediate_resends++;
	}

	/* Counted by what started it. */
	if (duplicates)
		endpoint->tcp.counters.fast_retransmits++;
	else
		endpoint->tcp.counters.sack_recoveries++;
}

/*
 * Tests RFC 6675's IsLost for the oldest segment sent: DupThresh segments,
 * or more than (DupThresh - 1) segments' bytes, are SACKed above it.  The
 * caller holds the socket lock.
 */
static int
tcp_sack_oldest_lost_locked(
	const struct tcp_endpoint *endpoint)
{
	const struct tcp_pending *entry;
	uint32_t held_bytes;
	uint32_t threshold;
	unsigned held_segments;
	unsigned position;
	unsigned sent;

	/* The oldest itself held or none sent: nothing to say. */
	sent = tcp_sent_count_locked(endpoint);
	if (sent < 2U)
		return 0;

	/* The oldest entry, which must be unacknowledged and carry data. */
	entry = &endpoint->tcp.send_queue[endpoint->tcp.send_first];
	if (entry->sacked != 0 || entry->length == 0)
		return 0;

	/* The segments and bytes held above it, until there are enough. */
	threshold = (TCP_DUPLICATE_ACKS_FAST - 1U) * tcp_segment_size_locked(endpoint);
	held_bytes = 0;
	held_segments = 0;
	for (position = 1; position < sent; position++) {
		entry = &endpoint->tcp.send_queue[tcp_send_slot(endpoint, position)];
		if (entry->sacked == 0)
			continue;

		/* Counts the SACKed bytes and segments. */
		held_bytes += entry->length;
		held_segments++;

		/* DupThresh segments, or more than DupThresh - 1 segments' bytes. */
		if (held_segments >= TCP_DUPLICATE_ACKS_FAST)
			return 1;

		/* More than DupThresh - 1 segments' bytes. */
		if (held_bytes > threshold)
			return 1;
	}

	/* Not lost yet. */
	return 0;
}

/*
 * Notes a segment an acknowledgement delivers, cumulatively or by SACK, for
 * RACK (RFC 8985 section 6.2, steps 1 and 3): the most recently sent one
 * delivered, the highest end delivered (RACK.fack), and a reordering when a
 * segment never resent is delivered below it.  The caller holds the socket
 * lock.
 *
 * Of two segments sent at the same microsecond, the later is the one with
 * the larger send number (tx_order), not the larger sequence number.
 *
 * Procedure referenced: RFC 8985 section 6.2 (RACK_sent_after, which breaks
 * a tie of send times by end sequence number); Linux 7.2
 * include/net/tcp.h (tcp_skb_sent_after, which net/ipv4/tcp_recovery.c
 * uses for the same tie-break).  The
 * tie-break by sequence assumes that segments sent at one time go in
 * sequence order, which a resend (the lowest sequence, sent after newer
 * data in the same microsecond) breaks; the send number is the true order,
 * so it gives the RFC's result where the assumption holds and the right one
 * where it does not.
 */
static void
tcp_rack_note_delivered_locked(
	struct tcp_endpoint *endpoint,
	const struct tcp_pending *entry)
{
	uint32_t end;
	int32_t later;
	int below;
	int newer;

	/* The sequence number after the segment. */
	end = entry->sequence + entry->advance;

	/* A segment never resent that comes below the highest delivered was reordered. */
	if (endpoint->tcp.rack_valid != 0 && entry->retransmitted == 0) {
		below = tcp_sequence_before(end, endpoint->tcp.rack_fack);
		if (below)
			endpoint->tcp.delivered_reordered = 1;
	}

	/* The highest end delivered. */
	newer = 1;
	if (endpoint->tcp.rack_valid != 0)
		newer = tcp_sequence_before(endpoint->tcp.rack_fack, end);

	/* Keeps the furthest delivered end. */
	if (newer)
		endpoint->tcp.rack_fack = end;

	/* The most recently sent of the ones delivered (ties by send number). */
	later = (int32_t)(entry->sent_us - endpoint->tcp.delivered_xmit_us);
	newer = 0;
	if (endpoint->tcp.delivered_valid == 0) {
		newer = 1;
	} else if (later > 0) {
		newer = 1;
	} else if (later == 0) {
		newer = (int32_t)(entry->tx_order - endpoint->tcp.delivered_order) > 0;
	}

	/* A segment newer than the last delivered moves the delivered mark forward. */
	if (newer) {
		endpoint->tcp.delivered_xmit_us = entry->sent_us;
		endpoint->tcp.delivered_end = end;
		endpoint->tcp.delivered_order = entry->tx_order;
		endpoint->tcp.delivered_retransmitted = entry->retransmitted;
		endpoint->tcp.delivered_valid = 1;
	}
}

/*
 * Runs RACK for an acknowledgement (RFC 8985 section 6.2): takes what it
 * delivered into RACK.xmit_ts, RACK.rtt and the least round trip, then
 * marks lost every segment sent before the most recently delivered one
 * whose RACK.rtt and reordering window have passed, and arms the reordering
 * timer for the earliest still to come.  Reports whether it marked any, or
 * outside a recovery found one marked lost and not resent (left by the
 * last recovery), which starts the next one.  The caller holds the socket
 * lock.
 */
static int
tcp_rack_detect_locked(
	struct tcp_endpoint *endpoint,
	int dsack,
	uint64_t now_tick)
{
	struct tcp_pending *entry;
	uint64_t timeout;
	uint64_t window_ticks;
	uint32_t now_us;
	uint32_t rtt;
	uint32_t reo_wnd;
	uint32_t wait;
	int32_t remaining;
	int32_t later;
	unsigned position;
	unsigned sent;
	int marked;
	int newer;
	int expired;
	int reckoned;
	int probe;
	int have_now_us;

	/* Only with RACK on. */
	if (tcp_rack_enabled == 0)
		return 0;

	/* Reads the clock in microseconds only when a sample or timer check needs it. */
	now_us = 0;
	have_now_us = 0;

	/*
	 * Step 2: the most recently sent segment delivered, unless it was
	 * resent and its round trip is too short to be the resend's (the
	 * original's acknowledgement).  "Too short" is under three quarters of
	 * the least round trip, not under it as the RFC has it: a round trip of
	 * tens of microseconds varies by more than that between samples.  The
	 * tail loss probe's segment is the probe's: its original would have
	 * been delivered two round trips before the probe went.
	 */
	if (endpoint->tcp.delivered_valid != 0) {
		now_us = tcp_now_us();
		have_now_us = 1;
		rtt = now_us - endpoint->tcp.delivered_xmit_us;
		probe = 0;
		if (endpoint->tcp.tlp_out != 0 && endpoint->tcp.delivered_end == endpoint->tcp.tlp_end)
			probe = 1;

		/* Takes the round trip when the resend or probe cannot mislead. */
		if (endpoint->tcp.delivered_retransmitted == 0 ||
		    probe ||
		    endpoint->tcp.rack_min_rtt_us == 0 ||
		    (uint64_t)rtt * 4U >= (uint64_t)endpoint->tcp.rack_min_rtt_us * 3U) {
			endpoint->tcp.rack_rtt_us = rtt;
			later = (int32_t)(endpoint->tcp.delivered_xmit_us - endpoint->tcp.rack_xmit_us);
			newer = 0;
			if (endpoint->tcp.rack_valid == 0 || later > 0)
				newer = 1;
			else if (later == 0)
				newer = (int32_t)(endpoint->tcp.delivered_order - endpoint->tcp.rack_order) > 0;

			/* Keeps the delivery that was sent last. */
			if (newer) {
				endpoint->tcp.rack_xmit_us = endpoint->tcp.delivered_xmit_us;
				endpoint->tcp.rack_end = endpoint->tcp.delivered_end;
				endpoint->tcp.rack_order = endpoint->tcp.delivered_order;
			}

			/* RACK now has a delivered segment to measure against. */
			endpoint->tcp.rack_valid = 1;

			/* The least round trip of the window, started over when the window has passed. */
			expired = 0;
			window_ticks = kern_ms_to_ticks(TCP_RACK_MIN_RTT_WINDOW_MS);
			if (now_tick - endpoint->tcp.rack_min_rtt_tick >= window_ticks)
				expired = 1;

			/* Keeps the smallest round trip of the window. */
			if (endpoint->tcp.rack_min_rtt_us == 0 || rtt < endpoint->tcp.rack_min_rtt_us || expired) {
				endpoint->tcp.rack_min_rtt_us = rtt;
				endpoint->tcp.rack_min_rtt_tick = now_tick;
			}
		}
	}

	/* Step 3: a reordering seen. */
	if (endpoint->tcp.delivered_reordered != 0)
		endpoint->tcp.rack_reordering_seen = 1;

	/* Nothing delivered yet: nothing to measure the others by. */
	if (endpoint->tcp.rack_valid == 0)
		return 0;

	/* Step 4: a D-SACK widens the reordering window; the window itself is reckoned when a segment needs it. */
	tcp_rack_dsack_locked(endpoint, dsack);
	reo_wnd = 0;
	reckoned = 0;

	/* Step 5: each segment sent before the most recently delivered one, not held and not already lost. */
	marked = 0;
	wait = 0;
	sent = tcp_sent_count_locked(endpoint);
	for (position = 0; position < sent; position++) {
		entry = &endpoint->tcp.send_queue[tcp_send_slot(endpoint, position)];
		if (entry->sacked != 0 || entry->length == 0)
			continue;

		/* A lost entry that was not resent is already counted; outside a recovery it still asks for one. */
		if (entry->lost != 0 && entry->resent == 0) {
			if (endpoint->tcp.recovery == 0)
				marked = 1;
			continue;
		}

		/*
		 * Only one sent before RACK.xmit_ts (ties by send number).  Outside
		 * a recovery the segments never resent went in sequence order, so
		 * the first of them sent later ends the search.
		 */
		later = (int32_t)(entry->sent_us - endpoint->tcp.rack_xmit_us);
		if (later > 0) {
			if (entry->retransmitted == 0 && endpoint->tcp.recovery == 0)
				break;

			continue;
		}

		/* Segments sent at the same moment compare by send number; one sent with or after RACK.xmit_ts's is not older. */
		if (later == 0) {
			if ((int32_t)(entry->tx_order - endpoint->tcp.rack_order) >= 0)
				continue;
		}

		/* The reordering window, once. */
		if (!reckoned) {
			reo_wnd = tcp_rack_reo_wnd_locked(endpoint);
			reckoned = 1;
		}

		/* Lost once RACK.rtt and the window have passed since it went; else the time left. */
		if (!have_now_us) {
			now_us = tcp_now_us();
			have_now_us = 1;
		}
		remaining = (int32_t)(entry->sent_us + endpoint->tcp.rack_rtt_us + reo_wnd - now_us);
		if (remaining <= 0) {
			entry->lost = 1;
			entry->resent = 0;
			endpoint->tcp.counters.rack_lost++;
			tcp_rate_lost_locked(endpoint, entry);
			marked = 1;
		} else if ((uint32_t)remaining > wait) {
			wait = (uint32_t)remaining;
		}
	}

	/* The reordering timer for the one still to come, or none (the probe's may be armed then). */
	if (wait != 0) {
		timeout = kern_us_to_ticks(wait);
		if (timeout == 0)
			timeout = 1;

		/* Arms the reordering timer. */
		endpoint->tcp.loss_deadline = now_tick + timeout;
		endpoint->tcp.loss_timer = TCP_LOSS_TIMER_RACK;
	} else if (endpoint->tcp.loss_timer == TCP_LOSS_TIMER_RACK) {
		endpoint->tcp.loss_deadline = 0;
		endpoint->tcp.loss_timer = TCP_LOSS_TIMER_NONE;
		tcp_tlp_arm_locked(endpoint, now_tick);
	}

	/* Reports whether any was marked lost. */
	return marked;
}

/*
 * Takes a D-SACK into RACK's reordering window (RFC 8985 section 6.2,
 * step 4): once a round, the multiple grows by one, and the next
 * TCP_RACK_REO_WND_PERSIST recoveries keep it.  The caller holds the socket
 * lock.
 */
static void
tcp_rack_dsack_locked(
	struct tcp_endpoint *endpoint,
	int dsack)
{
	int passed;

	/* A D-SACK round ends once SND.UNA passes its end. */
	if (endpoint->tcp.rack_dsack_round_set != 0) {
		passed = tcp_sequence_at_or_before(endpoint->tcp.rack_dsack_round, endpoint->tcp.send_unacknowledged);
		if (passed)
			endpoint->tcp.rack_dsack_round_set = 0;
	}

	/* A D-SACK outside a round widens the window, kept for a while. */
	if (dsack && endpoint->tcp.rack_dsack_round_set == 0) {
		endpoint->tcp.rack_dsack_round = tcp_sent_end_locked(endpoint);
		endpoint->tcp.rack_dsack_round_set = 1;
		if (endpoint->tcp.rack_reo_wnd_mult < TCP_RACK_REO_WND_MULT_MAX)
			endpoint->tcp.rack_reo_wnd_mult++;

		/* Keeps the wider window for a while. */
		endpoint->tcp.rack_reo_wnd_persist = TCP_RACK_REO_WND_PERSIST;
	}

	/* The reordering window is at least one step. */
	if (endpoint->tcp.rack_reo_wnd_mult == 0)
		endpoint->tcp.rack_reo_wnd_mult = 1;
}

/*
 * Gives RACK's reordering window in microseconds (RFC 8985 section 6.2,
 * step 4): 0 while no reordering was seen and a recovery runs or DupThresh
 * segments are held; else a quarter of the least round trip times
 * reo_wnd_mult, at most SRTT.  The caller holds the socket lock.
 */
static uint32_t
tcp_rack_reo_wnd_locked(
	const struct tcp_endpoint *endpoint)
{
	const struct tcp_pending *entry;
	uint64_t window;
	unsigned position;
	unsigned sent;
	unsigned held;
	unsigned mult;

	/* No reordering seen: none in a recovery or once DupThresh segments are held. */
	if (endpoint->tcp.rack_reordering_seen == 0) {
		if (endpoint->tcp.recovery != 0)
			return 0;

		/* Starts counting the SACKed entries. */
		held = 0;
		sent = tcp_sent_count_locked(endpoint);
		for (position = 0; position < sent; position++) {
			entry = &endpoint->tcp.send_queue[tcp_send_slot(endpoint, position)];
			if (entry->sacked != 0)
				held++;
		}

		/* Enough SACKed segments make the loss certain without waiting for a reordering timer. */
		if (held >= TCP_DUPLICATE_ACKS_FAST)
			return 0;
	}

	/* A quarter of the least round trip times the multiple (one before any D-SACK), at most SRTT. */
	mult = endpoint->tcp.rack_reo_wnd_mult;
	if (mult == 0)
		mult = 1;

	/* A quarter of the least round trip for each step, within the smoothed one. */
	window = (uint64_t)endpoint->tcp.rack_min_rtt_us / 4U * mult;
	if (window > endpoint->tcp.srtt_us)
		window = endpoint->tcp.srtt_us;

	/* Succeeded: the window. */
	return (uint32_t)window;
}

/*
 * Runs RACK's reordering timer when it is due (RFC 8985 section 6.3):
 * marks the segments now lost and starts a recovery for them when none
 * runs.  Reports whether the caller is to send the lost ones (a recovery
 * with SACK runs).  The caller holds the socket lock.
 */
static int
tcp_rack_timer_locked(
	struct tcp_endpoint *endpoint,
	uint64_t now)
{
	int marked;

	/* Only the reordering timer, when it is due. */
	if (endpoint->tcp.loss_timer != TCP_LOSS_TIMER_RACK)
		return 0;

	/* The timer is due. */
	if (endpoint->tcp.loss_deadline == 0 || endpoint->tcp.loss_deadline > now)
		return 0;

	/* The reordering timer is spent. */
	endpoint->tcp.loss_deadline = 0;
	endpoint->tcp.loss_timer = TCP_LOSS_TIMER_NONE;

	/* Nothing new was delivered: the segments are judged by what was. */
	endpoint->tcp.delivered_valid = 0;
	endpoint->tcp.delivered_reordered = 0;
	marked = tcp_rack_detect_locked(endpoint, 0, now);
	if (!marked)
		return 0;

	/* A recovery for them, unless one runs. */
	if (endpoint->tcp.recovery == 0) {
		tcp_recovery_enter_locked(endpoint, 0);

		/* No acknowledgement runs PRR here: the window is the threshold, so that the lost ones go now. */
		if (endpoint->tcp.prr_on != 0 && endpoint->tcp.cwnd < endpoint->tcp.ssthresh)
			endpoint->tcp.cwnd = endpoint->tcp.ssthresh;
	}

	/* No new data passes the lost ones before they are resent. */
	endpoint->tcp.resend_waits = TCP_RESEND_WAITS_WINDOW;

	/* Succeeded: the lost ones are to go. */
	return 1;
}

/*
 * Counts a resend made within a fast recovery: PRR counts it as sent and
 * in the network (RFC 6937), and the undo as one more resend a D-SACK may
 * show needless (RFC 3708).  The caller holds the socket lock.
 */
static void
tcp_recovery_resent_locked(
	struct tcp_endpoint *endpoint,
	uint32_t length)
{
	/* PRR's counts. */
	if (endpoint->tcp.prr_on != 0) {
		endpoint->tcp.prr_out += length;
		endpoint->tcp.prr_pipe += length;
	}

	/* The undo's. */
	if (endpoint->tcp.undo_on != 0) {
		endpoint->tcp.undo_resent++;
		endpoint->tcp.undo_retrans++;
	}
}

/*
 * Gives RFC 6675's pipe: the bytes of the segments sent that are still in
 * the network, each segment not SACKed and not lost once, and a resend once
 * more.  The caller holds the socket lock.
 */
static uint32_t
tcp_sack_pipe_locked(
	const struct tcp_endpoint *endpoint)
{
	const struct tcp_pending *entry;
	uint32_t pipe;
	unsigned position;
	unsigned sent;

	/* Each segment sent. */
	pipe = 0;
	sent = tcp_sent_count_locked(endpoint);
	for (position = 0; position < sent; position++) {
		entry = &endpoint->tcp.send_queue[tcp_send_slot(endpoint, position)];
		if (entry->sacked != 0)
			continue;

		/* Not lost: in the network once. */
		if (entry->lost == 0)
			pipe += entry->advance;

		/* Resent: once more. */
		if (entry->resent != 0)
			pipe += entry->advance;
	}

	/* Succeeded: the bytes in the network. */
	return pipe;
}

/*
 * Takes an acknowledgement within a recovery into PRR (RFC 6937, PRR-SSRB):
 * the bytes it delivered, then the window for what may go now.  What an
 * earlier acknowledgement allowed and has not gone yet (cwnd less prr_pipe)
 * counts as sent and in the network, so what is allowed does not depend on
 * whether anything went between two acknowledgements.  The caller holds the
 * socket lock.
 */
static void
tcp_prr_ack_locked(
	struct tcp_endpoint *endpoint,
	uint32_t delivered)
{
	uint64_t share;
	int64_t sndcnt;
	int64_t limit;
	int64_t out;
	uint32_t credit;
	uint32_t in_network;
	uint32_t pipe;
	uint32_t mss;
	uint32_t ssthresh;

	/* What was allowed and has not gone: the window above what is counted in the network. */
	credit = 0;
	if (endpoint->tcp.cwnd > endpoint->tcp.prr_pipe)
		credit = endpoint->tcp.cwnd - endpoint->tcp.prr_pipe;

	/* The delivered bytes, what is in the network now, and both pipe and what went with the credit. */
	endpoint->tcp.prr_delivered += delivered;
	in_network = tcp_sack_pipe_locked(endpoint);
	pipe = in_network + credit;
	out = (int64_t)endpoint->tcp.prr_out + (int64_t)credit;
	mss = tcp_segment_size_locked(endpoint);
	ssthresh = endpoint->tcp.ssthresh;

	/* Above the threshold: the cut's share of what was delivered, less what went. */
	if (pipe > ssthresh) {
		share = 0;
		if (endpoint->tcp.prr_recover_fs != 0) {
			share = ((uint64_t)endpoint->tcp.prr_delivered * ssthresh + endpoint->tcp.prr_recover_fs - 1U) /
			    endpoint->tcp.prr_recover_fs;
		}

		/* What may go is the share, less what already went. */
		sndcnt = (int64_t)share - out;
	} else {
		/* At or below it: slow start up to it, no faster than the deliveries (SSRB). */
		limit = (int64_t)endpoint->tcp.prr_delivered - out;
		if (limit < (int64_t)delivered)
			limit = (int64_t)delivered;

		/* One segment more than what was delivered. */
		limit += mss;
		sndcnt = (int64_t)ssthresh - (int64_t)pipe;
		if (sndcnt > limit)
			sndcnt = limit;
	}

	/* Never less than nothing. */
	if (sndcnt < 0)
		sndcnt = 0;

	/* The window for the output: what is in the network, the credit and what may join them. */
	endpoint->tcp.prr_pipe = in_network;
	endpoint->tcp.cwnd = pipe + (uint32_t)sndcnt;
}

/*
 * Takes a D-SACK into the undo (RFC 3708, as Linux's tcp_check_dsack): one
 * that reports data sent after the cut, below the acknowledgement, shows a
 * resend needless.  Outside a recovery, the last of them undoes the cut.
 * The caller holds the socket lock.
 */
static void
tcp_undo_dsack_locked(
	struct tcp_endpoint *endpoint,
	uint32_t end)
{
	int after;

	/* Only while a cut may be undone, for data after it. */
	if (endpoint->tcp.undo_on == 0 || endpoint->tcp.undo_retrans == 0)
		return;

	/* Only an entry after the marker. */
	after = tcp_sequence_before(endpoint->tcp.undo_marker, end);
	if (!after)
		return;

	/* One resend fewer that may have been needed. */
	endpoint->tcp.undo_retrans--;

	/* Outside the recovery, the cut goes once none is left. */
	if (endpoint->tcp.recovery == 0)
		tcp_undo_try_locked(endpoint);
}

/*
 * Undoes the last cut when every resend since it proved needless (RFC 3708).
 * The caller holds the socket lock.
 */
static void
tcp_undo_try_locked(
	struct tcp_endpoint *endpoint)
{
	/* Only a cut with resends, all shown needless. */
	if (endpoint->tcp.undo_on == 0)
		return;

	/* Only when every resend was shown needless. */
	if (endpoint->tcp.undo_resent == 0 || endpoint->tcp.undo_retrans != 0)
		return;

	/*
	 * Every resend of the recovery proved needless (D-SACK): the segments
	 * the loss detection took for lost arrived later than RACK's window
	 * allowed, a reordering to remember (with reordering seen, the window
	 * is min_RTT / 4 and D-SACKs widen it).
	 *
	 * RFC 8985 section 6.2 step 4.
	 */
	endpoint->tcp.rack_reordering_seen = 1;

	/* Succeeded: the cut is undone. */
	tcp_undo_locked(endpoint);
}

/*
 * Restores the window and threshold a needless cut took (Linux's
 * tcp_undo_cwnd_reduction): each back to at least what it was.  The caller
 * holds the socket lock.
 */
static void
tcp_undo_locked(
	struct tcp_endpoint *endpoint)
{
	/* A cut ECN marks answered too stays: they showed the congestion real. */
	if (endpoint->tcp.ecn_no_undo != 0) {
		endpoint->tcp.undo_on = 0;
		return;
	}

	/* BBR restores its window and bounds itself (draft-ietf-ccwg-bbr section 5.6.3). */
	if (endpoint->tcp.cc == TCP_CC_BBR) {
		tcp_bbr_spurious(&endpoint->tcp.bbr, endpoint->tcp.cwnd);
		endpoint->tcp.cwnd = endpoint->tcp.bbr.cwnd;
		tcp_cwnd_usage_reset_locked(endpoint);
		endpoint->tcp.undo_on = 0;
		endpoint->tcp.counters.undo_events++;
		return;
	}

	/* The window and the threshold as they were, or larger. */
	if (endpoint->tcp.cwnd < endpoint->tcp.undo_cwnd)
		endpoint->tcp.cwnd = endpoint->tcp.undo_cwnd;

	/* The threshold as it was, or larger. */
	if (endpoint->tcp.ssthresh < endpoint->tcp.undo_ssthresh)
		endpoint->tcp.ssthresh = endpoint->tcp.undo_ssthresh;

	/* Restarts the growth from the restored window. */
	endpoint->tcp.cwnd_acked = 0;
	endpoint->tcp.cubic_epoch_started = 0;
	tcp_cwnd_usage_reset_locked(endpoint);

	/* Counted, and nothing more to undo. */
	endpoint->tcp.undo_on = 0;
	endpoint->tcp.counters.undo_events++;
}

/*
 * Takes an acknowledgement after a timeout into F-RTO (RFC 5682 section
 * 2.1).  The first: a duplicate, one that does not take the resent segment,
 * or one that takes all that was sent goes the usual way (go-back-N);
 * else, with new data to send, two new segments may go beyond the window.
 * The second: one that moves SND.UNA shows the timeout spurious, and the
 * cut is undone; a duplicate goes the usual way.  Reports whether output
 * is to run.  The caller holds the socket lock.
 */
static int
tcp_frto_ack_locked(
	struct tcp_endpoint *endpoint,
	uint32_t acknowledgement,
	int moved,
	uint64_t now)
{
	int short_of;
	int all;

	/* The first acknowledgement after the resend. */
	if (endpoint->tcp.frto_state == 1U) {
		short_of = tcp_sequence_before(acknowledgement, endpoint->tcp.frto_resent_end);
		all = tcp_sequence_at_or_before(endpoint->tcp.frto_recover, acknowledgement);
		if (!moved || short_of || endpoint->tcp.send_unsent == 0) {
			tcp_frto_fall_back_locked(endpoint, now);
			return 1;
		}

		/* An acknowledgement of everything up to the recovery point ends F-RTO. */
		if (all) {
			endpoint->tcp.frto_state = 0;
			return 0;
		}

		/* Two new segments go. */
		endpoint->tcp.frto_allow = 2U * tcp_segment_size_locked(endpoint);
		endpoint->tcp.frto_state = 2;
		endpoint->tcp.output_retry_on_pass = 1;
		if (endpoint->tcp.output_retry_deadline == 0)
			endpoint->tcp.output_retry_deadline = now;

		/* Succeeded: two new segments are allowed. */
		return 1;
	}

	/* The second: data never resent taken, so the timeout was spurious. */
	if (moved) {
		endpoint->tcp.frto_state = 0;
		endpoint->tcp.frto_allow = 0;
		endpoint->tcp.counters.spurious_rtos++;
		endpoint->tcp.undo_on = 1;
		tcp_undo_locked(endpoint);
		return 1;
	}

	/* A duplicate: the usual way. */
	tcp_frto_fall_back_locked(endpoint, now);
	return 1;
}

/*
 * Leaves F-RTO for the usual recovery after a timeout (RFC 5681 section
 * 3.1, go-back-N): a recovery up to what was sent, and every segment still
 * out made unsent again to go in slow start.  The caller holds the socket
 * lock.
 */
static void
tcp_frto_fall_back_locked(
	struct tcp_endpoint *endpoint,
	uint64_t now)
{
	unsigned rewind;
	unsigned sent;
	unsigned first;
	int partial;

	/* F-RTO ends, and the Eifel detection with it. */
	endpoint->tcp.frto_state = 0;
	endpoint->tcp.frto_allow = 0;
	endpoint->tcp.eifel_state = TCP_EIFEL_NONE;

	/* Nothing is left in flight: nothing to go back for. */
	sent = tcp_sent_count_locked(endpoint);
	if (sent == 0)
		return;

	/* The recovery up to what was sent, the segments out made unsent (not while a writer sends). */
	endpoint->tcp.recover = tcp_sent_end_locked(endpoint);
	endpoint->tcp.recovery = 1;
	endpoint->tcp.duplicate_acks = 0;
	endpoint->tcp.dupack_guard = 0;
	if (endpoint->tcp.send_flushing == 0) {
		endpoint->tcp.recovery_by_timeout = 1;

		/*
		 * An oldest entry the peer acknowledged a part of stays sent,
		 * for the sent end never to fall before SND.UNA: what is left of
		 * it goes again from SND.UNA at once (with SACK as a hole for
		 * the SACK resends, else by the timer), as the go-back-N does,
		 * and the entries after it are unsent again.
		 */
		first = 0;
		partial = tcp_sequence_before(endpoint->tcp.send_queue[endpoint->tcp.send_first].sequence,
		    endpoint->tcp.send_unacknowledged);
		if (partial) {
			first = 1;
			if (endpoint->tcp.sack_on != 0) {
				endpoint->tcp.send_queue[endpoint->tcp.send_first].lost = 1;
				endpoint->tcp.send_queue[endpoint->tcp.send_first].resent = 0;
			} else {
				endpoint->tcp.retransmit_deadline = now;
				endpoint->tcp.retransmit_immediate = TCP_IMMEDIATE_LOSS;
				endpoint->tcp.counters.immediate_resends++;
			}
		}

		/* The entries after the oldest, or all of them, are unsent again. */
		for (rewind = first; rewind < sent; rewind++)
			endpoint->tcp.send_queue[tcp_send_slot(endpoint, rewind)].rewound = 1;

		/* The entries from there are sent again. */
		endpoint->tcp.send_unsent = endpoint->tcp.send_count - first;
	} else {
		endpoint->tcp.recovery_by_timeout = 2;
	}

	/* The output sends them; the window's use is measured afresh. */
	endpoint->tcp.output_retry_on_pass = 1;
	if (endpoint->tcp.output_retry_deadline == 0)
		endpoint->tcp.output_retry_deadline = now;

	/* Measures the window's use afresh. */
	tcp_cwnd_usage_reset_locked(endpoint);
}

/*
 * Notes a resend for the Eifel detection (RFC 3522 section 3.2): the first
 * resend of a cut that may be undone keeps the TSval, read before the
 * resend goes so that it is no later than the one the resend carries, and
 * the end of the segment.  The caller holds the socket lock.
 */
static void
tcp_eifel_resend_locked(
	struct tcp_endpoint *endpoint,
	uint32_t end)
{
	/* Only the first resend since the cut. */
	if (endpoint->tcp.eifel_state != TCP_EIFEL_ARMED)
		return;

	/* Its time (stamped as a segment is, so the resend's is no earlier) and its end. */
	endpoint->tcp.eifel_ts = tcp_timestamp_stamp(endpoint);
	endpoint->tcp.eifel_end = end;
	endpoint->tcp.eifel_state = TCP_EIFEL_SENT;
}

/*
 * Takes the acknowledgement of the first resend into the Eifel detection
 * (RFC 3522 section 3.2): one whose TSecr is older than the resend
 * answers the segment sent before it, so the resend was needless.  The
 * cut is then undone (Linux's tcp_try_undo_partial and tcp_try_undo_loss):
 * a timeout F-RTO checks proves spurious at once, and a fast recovery ends
 * with its loss marks cleared (the loss detection finds a real loss again).
 * Only the first acknowledgement that covers the resend counts.  Reports
 * whether output is to run.  The caller holds the socket lock.
 */
static int
tcp_eifel_ack_locked(
	struct tcp_endpoint *endpoint,
	uint32_t acknowledgement,
	int timestamped,
	uint32_t echo,
	uint64_t now)
{
	struct tcp_pending *entry;
	unsigned position;
	unsigned sent;
	uint64_t timeout;
	int covered;
	int earlier;

	/* Only the acknowledgement that covers the resend, once. */
	if (endpoint->tcp.eifel_state != TCP_EIFEL_SENT)
		return 0;

	/* The acknowledgement must cover the resend. */
	covered = tcp_sequence_at_or_before(endpoint->tcp.eifel_end, acknowledgement);
	if (!covered)
		return 0;

	/* The state is settled. */
	endpoint->tcp.eifel_state = TCP_EIFEL_NONE;

	/* The echo of a sending before the resend. */
	if (!timestamped)
		return 0;

	/* The echo must be of a sending before the resend. */
	earlier = tcp_sequence_before(echo, endpoint->tcp.eifel_ts);
	if (!earlier)
		return 0;

	/* A timeout F-RTO checks was spurious, as its second acknowledgement would show. */
	if (endpoint->tcp.frto_state != 0) {
		endpoint->tcp.frto_state = 0;
		endpoint->tcp.frto_allow = 0;
		endpoint->tcp.counters.spurious_rtos++;
		endpoint->tcp.undo_on = 1;
		tcp_undo_locked(endpoint);
		return 1;
	}

	/* A fast recovery's cut, while it may still be undone. */
	if (endpoint->tcp.undo_on == 0)
		return 0;

	/* The recovery ends: no more resends for the losses it found. */
	if (endpoint->tcp.recovery != 0) {
		endpoint->tcp.recovery = 0;
		endpoint->tcp.recovery_by_timeout = 0;
		endpoint->tcp.prr_on = 0;
		for (position = 0; position < endpoint->tcp.send_count; position++) {
			entry = &endpoint->tcp.send_queue[tcp_send_slot(endpoint, position)];
			entry->resent = 0;
			entry->lost = 0;
		}

		/* The resend of the next hole the acknowledgement asked for waits for the timeout instead. */
		if (endpoint->tcp.retransmit_immediate == TCP_IMMEDIATE_LOSS) {
			endpoint->tcp.retransmit_immediate = 0;
			sent = tcp_sent_count_locked(endpoint);
			if (sent != 0) {
				timeout = tcp_backoff_timeout(tcp_rto_locked(endpoint), endpoint->tcp.rto_backoff);
				endpoint->tcp.retransmit_deadline = now + timeout;
			}
		}
	}

	/*
	 * The first resend's segment had arrived (Eifel): the segments the
	 * loss detection took for lost arrived later than RACK's window
	 * allowed, a reordering to remember (with reordering seen, the window
	 * is min_RTT / 4 and D-SACKs widen it).
	 *
	 * RFC 8985 section 6.2 step 4.
	 * Procedure referenced: Linux 7.2 net/ipv4/tcp_input.c
	 * (tcp_try_undo_partial: a hole filled by the delayed original notes
	 * reordering, tcp_check_sack_reordering).
	 */
	endpoint->tcp.rack_reordering_seen = 1;

	/* The window and threshold as they were; the output sends what they let go. */
	tcp_undo_locked(endpoint);
	if (endpoint->tcp.send_unsent != 0) {
		endpoint->tcp.output_retry_on_pass = 1;
		if (endpoint->tcp.output_retry_deadline == 0)
			endpoint->tcp.output_retry_deadline = now;
	}

	/* Succeeded: the cut is undone. */
	return 1;
}

/* Gives the flags ACE's three bits make, with *ae set for AE (RFC 9768 section 3.2.2). */
static uint8_t
tcp_ace_flags(
	unsigned ace,
	int *ae)
{
	uint8_t flags;

	/* AE apart, CWR and ECE in the flags byte. */
	flags = 0;
	if ((ace & TCP_ACE_AE) != 0)
		*ae = 1;

	/* CWR is part of the counter. */
	if ((ace & TCP_ACE_CWR) != 0)
		flags |= TCP_CWR;

	/* ECE is part of the counter. */
	if ((ace & TCP_ACE_ECE) != 0)
		flags |= TCP_ECE;

	/* Succeeded: the flags. */
	return flags;
}

/*
 * Gives the ECN flags a segment carries, with *ae set for AE: a first
 * SYN's request for what net.tcp.ecn asked (RFC 3168 section 6.1.1, RFC
 * 9768 section 3.1.1), a first SYN-ACK's answer (table 2 of RFC 9768 for
 * Accurate ECN: the ECN field the SYN came with), and later ECE under RFC
 * 3168, with the CWR the caller put in flags, or the ACE counter under
 * Accurate ECN.  A resent SYN or SYN-ACK, a reset, and a connection
 * without ECN carry none.  pure says the segment is a pure
 * acknowledgement, which on the client carries ACE's handshake encoding
 * until data comes (RFC 9768 section 3.2.2.1).  Read without the socket
 * lock, as the output reads the acknowledgement.
 */
static uint8_t
tcp_ecn_output_flags(
	struct tcp_endpoint *endpoint,
	uint8_t flags,
	int pure,
	int *ae)
{
	unsigned field;
	unsigned ace;
	unsigned ece;
	unsigned on;
	uint8_t ecn;

	/* A reset carries none. */
	if ((flags & TCP_RST) != 0)
		return 0;

	/* A first SYN asks for what the connection asks for; a resent one goes without ECN (RFC 3168 section 6.1.1.1). */
	if ((flags & (TCP_SYN | TCP_ACK)) == TCP_SYN) {
		if (endpoint->tcp.syn_timed_out != 0)
			return 0;

		/* A SYN asking for Accurate ECN sets both flags and the AE bit. */
		if (endpoint->tcp.ecn_mode == TCP_ECN_ACCURATE) {
			*ae = 1;
			return TCP_CWR | TCP_ECE;
		}

		/* Classic ECN answers with both flags. */
		if (endpoint->tcp.ecn_mode == TCP_ECN_ON)
			return TCP_CWR | TCP_ECE;

		/* Anything else asks for nothing. */
		return 0;
	}

	/* A first SYN-ACK answers what the handshake agreed; a resent one goes without ECN. */
	on = endpoint->tcp.ecn_on;
	if ((flags & TCP_SYN) != 0) {
		if (endpoint->tcp.syn_timed_out != 0)
			return 0;

		/* Classic ECN answers with ECE. */
		if (on == TCP_ECN_STATE_CLASSIC)
			return TCP_ECE;

		/* Anything but Accurate ECN answers with nothing. */
		if (on != TCP_ECN_STATE_ACCURATE)
			return 0;

		/* Accurate ECN feeds the SYN's ECN field back. */
		field = endpoint->tcp.ecn_syn_field;
		ace = TCP_ACCECN_ACE_NOT_ECT;
		if (field == PACKET_BUF_ECN_ECT1)
			ace = TCP_ACCECN_ACE_ECT1;
		else if (field == PACKET_BUF_ECN_ECT0)
			ace = TCP_ACCECN_ACE_ECT0;
		else if (field == PACKET_BUF_ECN_CE)
			ace = TCP_ACCECN_ACE_CE;

		/* Takes the flags the codepoint makes. */
		ecn = tcp_ace_flags(ace, ae);
		return ecn;
	}

	/* RFC 3168: ECE while the receiver owes it, and the caller's CWR. */
	if (on == TCP_ECN_STATE_CLASSIC) {
		ecn = (uint8_t)(flags & TCP_CWR);
		ece = atomic_load_acquire(&endpoint->tcp.ecn_ece);
		if (ece != 0)
			ecn |= TCP_ECE;

		/* Succeeded: the flags the state calls for. */
		return ecn;
	}

	/* No ECN: no CWR either. */
	if (on != TCP_ECN_STATE_ACCURATE)
		return 0;

	/* Accurate ECN: r.cep's low bits, or on the client's pure acknowledgements the SYN-ACK's field. */
	ace = atomic_load_acquire(&endpoint->tcp.ecn_r_cep) & TCP_ACE_MASK;
	if (pure && endpoint->tcp.ecn_handshake_ace != 0)
		ace = endpoint->tcp.ecn_handshake_ace;

	/* The counter's flags. */
	ecn = tcp_ace_flags(ace, ae);

	/* Succeeded: the counter's flags. */
	return ecn;
}

/*
 * Takes the CWR a reaction to ECE owes (RFC 3168 section 6.1.2): the first
 * sending of the next data segment carries it (TCP_CWR, else 0), and
 * net.tcpstats counts it.  The caller holds the socket lock.
 */
static uint8_t
tcp_ecn_cwr_take_locked(
	struct tcp_endpoint *endpoint,
	uint8_t flags,
	size_t length,
	int resend)
{
	/* Only under RFC 3168, owed, on new data. */
	if (endpoint->tcp.ecn_on != TCP_ECN_STATE_CLASSIC || endpoint->tcp.ecn_cwr == 0)
		return 0;

	/* Not for a SYN, an empty segment or a resend. */
	if (length == 0 || resend || (flags & TCP_SYN) != 0)
		return 0;

	/* Taken, and counted. */
	endpoint->tcp.ecn_cwr = 0;
	endpoint->tcp.counters.cwr_out++;

	/* Succeeded: the segment carries CWR. */
	return TCP_CWR;
}

/*
 * Starts Accurate ECN on a connection (RFC 9768 section 3.2.1): both
 * halves' counters at their first values, the option as if it had said
 * them.  The caller holds the socket lock, or owns a child not yet found.
 */
static void
tcp_ecn_accurate_start_locked(
	struct tcp_endpoint *endpoint)
{
	/* The mode and the receiver's counters. */
	endpoint->tcp.ecn_on = TCP_ECN_STATE_ACCURATE;
	atomic_store_release(&endpoint->tcp.ecn_r_cep, TCP_ACCECN_CEP_START);
	atomic_store_release(&endpoint->tcp.ecn_r_e0b, TCP_ACCECN_E0B_START);
	atomic_store_release(&endpoint->tcp.ecn_r_e1b, TCP_ACCECN_E1B_START);
	atomic_store_release(&endpoint->tcp.ecn_r_ceb, 0);
	atomic_store_release(&endpoint->tcp.ecn_option_sent_e0b, TCP_ACCECN_E0B_START);
	atomic_store_release(&endpoint->tcp.ecn_option_sent_e1b, TCP_ACCECN_E1B_START);
	atomic_store_release(&endpoint->tcp.ecn_option_sent_ceb, 0);

	/* The sender's. */
	endpoint->tcp.ecn_s_cep = TCP_ACCECN_CEP_START;
	endpoint->tcp.ecn_s_e0b = TCP_ACCECN_E0B_START;
	endpoint->tcp.ecn_s_e1b = TCP_ACCECN_E1B_START;
	endpoint->tcp.ecn_s_ceb = 0;
}

/*
 * Agrees the ECN of a half-open child from its SYN (offer: ACE's bits of
 * the SYN's AE, CWR and ECE, and the IP ECN field above them), as
 * net.tcp.ecn allows: Accurate ECN for a SYN with all three or any
 * combination but none and CWR with ECE (RFC 9768 sections 3.1.1 and
 * 3.1.3), where net.tcp.ecn takes it; else RFC 3168's for a SYN with CWR
 * and ECE (RFC 3168 section 6.1.1).  The child is not yet found by a
 * segment.
 */
static void
tcp_ecn_passive_syn(
	struct tcp_endpoint *child,
	unsigned offer)
{
	unsigned bits;
	unsigned mode;
	int accurate;

	/* None when net.tcp.ecn says so; a passive open asks for nothing itself. */
	mode = tcp_ecn_mode;
	child->tcp.ecn_mode = TCP_ECN_OFF;
	child->tcp.ecn_on = TCP_ECN_STATE_NONE;
	if (mode == TCP_ECN_OFF)
		return;

	/* Takes the SYN's ECN bits. */
	bits = offer & TCP_ACE_MASK;

	/* Accurate ECN where net.tcp.ecn takes it and the SYN asks for it. */
	accurate = 0;
	if (mode == TCP_ECN_ACCURATE || mode == TCP_ECN_ACCURATE_ACCEPT) {
		if (bits != 0 && bits != (TCP_ACE_CWR | TCP_ACE_ECE))
			accurate = 1;
	}

	/* Accurate ECN starts on the field the SYN carried. */
	if (accurate) {
		tcp_ecn_accurate_start_locked(child);
		child->tcp.ecn_syn_field = (uint8_t)((offer >> TCP_ECN_OFFER_FIELD_SHIFT) & PACKET_BUF_ECN_MASK);
		child->tcp.ecn_ect = 1;
		child->tcp.ecn_respond = 1;
		return;
	}

	/* RFC 3168's for an ECN-setup SYN. */
	if ((bits & (TCP_ACE_CWR | TCP_ACE_ECE)) == (TCP_ACE_CWR | TCP_ACE_ECE)) {
		child->tcp.ecn_on = TCP_ECN_STATE_CLASSIC;
		child->tcp.ecn_ect = 1;
		child->tcp.ecn_respond = 1;
	}
}

/*
 * Takes a SYN-ACK's answer to this end's SYN into the connection's ECN
 * (RFC 3168 section 6.1.1, RFC 9768 table 2): flags and ae are its ECN
 * flags, field the ECN field its IP header came with.  Nothing after a
 * resent SYN, which went without ECN.  The caller holds the socket lock.
 */
static void
tcp_ecn_syn_ack_locked(
	struct tcp_endpoint *endpoint,
	uint8_t flags,
	int ae,
	unsigned field)
{
	unsigned ace;

	/* None unless this end asked, the first time. */
	endpoint->tcp.ecn_on = TCP_ECN_STATE_NONE;
	if (endpoint->tcp.syn_timed_out != 0)
		return;

	/* A request needs net.tcp.ecn to take it. */
	if (endpoint->tcp.ecn_mode != TCP_ECN_ON && endpoint->tcp.ecn_mode != TCP_ECN_ACCURATE)
		return;

	/* The answer as ACE's bits. */
	ace = 0;
	if (ae)
		ace |= TCP_ACE_AE;

	/* CWR is part of the answer. */
	if ((flags & TCP_CWR) != 0)
		ace |= TCP_ACE_CWR;

	/* ECE is part of the answer. */
	if ((flags & TCP_ECE) != 0)
		ace |= TCP_ACE_ECE;

	/* RFC 3168's request: ECE without CWR agrees. */
	if (endpoint->tcp.ecn_mode == TCP_ECN_ON) {
		if ((ace & (TCP_ACE_CWR | TCP_ACE_ECE)) == TCP_ACE_ECE) {
			endpoint->tcp.ecn_on = TCP_ECN_STATE_CLASSIC;
			endpoint->tcp.ecn_ect = 1;
			endpoint->tcp.ecn_respond = 1;
		}

		/* Classic ECN is decided by this answer alone. */
		return;
	}

	/* Accurate ECN's: RFC 3168's answer falls back to it; none and the reflection of the SYN are no ECN. */
	if (ace == TCP_ACE_ECE) {
		endpoint->tcp.ecn_on = TCP_ECN_STATE_CLASSIC;
		endpoint->tcp.ecn_ect = 1;
		endpoint->tcp.ecn_respond = 1;
		return;
	}

	/* No answer, and the reflection of the SYN's flags, leave ECN off. */
	if (ace == 0 || ace == TCP_ACE_MASK)
		return;

	/*
	 * Any other answer agrees Accurate ECN; the SYN went Not-ECT, so an
	 * answer that it came otherwise shows the path mangling the field, and
	 * this end's data goes Not-ECT (RFC 9768 section 3.2.2.3).  The
	 * reserved answer counts as the field unchanged (section 3.1.3).
	 */
	tcp_ecn_accurate_start_locked(endpoint);
	endpoint->tcp.ecn_respond = 1;
	endpoint->tcp.ecn_ect = 0;
	if (ace == TCP_ACCECN_ACE_NOT_ECT || ace == (TCP_ACE_AE | TCP_ACE_ECE))
		endpoint->tcp.ecn_ect = 1;

	/* The SYN marked CE on the way is congestion to answer, though s.cep stays (section 3.2.2.2). */
	if (ace == TCP_ACCECN_ACE_CE) {
		endpoint->tcp.counters.ce_delivered++;
		(void)tcp_ecn_react_locked(endpoint);
	}

	/*
	 * The SYN-ACK's own field: fed back by the pure acknowledgements
	 * until data comes (table 3), and a CE counted once in r.cep.
	 */
	endpoint->tcp.ecn_handshake_ace = TCP_ACCECN_ACE_NOT_ECT;
	if (field == PACKET_BUF_ECN_ECT1)
		endpoint->tcp.ecn_handshake_ace = TCP_ACCECN_ACE_ECT1;
	else if (field == PACKET_BUF_ECN_ECT0)
		endpoint->tcp.ecn_handshake_ace = TCP_ACCECN_ACE_ECT0;
	else if (field == PACKET_BUF_ECN_CE)
		endpoint->tcp.ecn_handshake_ace = TCP_ACCECN_ACE_CE;

	/* A CE-marked SYN counts as the first mark. */
	if (field == PACKET_BUF_ECN_CE) {
		atomic_store_release(&endpoint->tcp.ecn_r_cep, TCP_ACCECN_CEP_CE_SYN);
		endpoint->tcp.counters.ce_in++;
	}
}

/*
 * Takes the ACE of the pure acknowledgement without SACK blocks that
 * completes the handshake of an Accurate ECN server (RFC 9768 table 4):
 * how the SYN-ACK came, which went Not-ECT.  A zero says the client does
 * not feed back, and this end neither marks nor answers marks; a field
 * that came otherwise shows the path mangling it, and this end's data goes
 * Not-ECT (section 3.2.2.3); a CE is congestion to answer.  The caller
 * holds the socket lock.
 */
static void
tcp_ecn_handshake_ack_locked(
	struct tcp_endpoint *endpoint,
	unsigned ace)
{
	/* Only for an Accurate ECN server. */
	if (endpoint->tcp.ecn_on != TCP_ECN_STATE_ACCURATE)
		return;

	/* What each value says. */
	switch (ace) {
	case 0:
		endpoint->tcp.ecn_ect = 0;
		endpoint->tcp.ecn_respond = 0;
		break;
	case TCP_ACCECN_ACE_CE:
		endpoint->tcp.ecn_s_cep = TCP_ACCECN_CEP_CE_SYN;
		endpoint->tcp.ecn_ect = 0;
		endpoint->tcp.counters.ce_delivered++;
		(void)tcp_ecn_react_locked(endpoint);
		break;
	case TCP_ACCECN_ACE_ECT1:
	case TCP_ACCECN_ACE_ECT0:
		endpoint->tcp.ecn_ect = 0;
		break;
	default:
		break;
	}
}

/*
 * Takes the ECN field of an acceptable segment into what the receiver
 * feeds back (RFC 3168 section 6.1.3, RFC 9768 section 3.2): under RFC
 * 3168, a CE has ECE set on what this end sends until a segment with CWR
 * comes; under Accurate ECN, the counters move by the packet and its
 * payload.  Reports whether an acknowledgement is to go at once: a data
 * segment marked CE after one that was not (Change-Triggered), or enough
 * marks since the last acknowledgement (Increment-Triggered, section
 * 3.2.2.5.1).  net.tcpstats counts the CE.  A packet GRO merged comes as
 * its segments (segments, all with one ECN field) and payload bytes
 * together.  The caller holds the socket lock.
 */
static int
tcp_ecn_receive_locked(
	struct tcp_endpoint *endpoint,
	unsigned field,
	uint8_t flags,
	size_t payload,
	unsigned segments)
{
	unsigned marks;
	int ce;
	int now;

	/* Nothing without ECN. */
	if (endpoint->tcp.ecn_on == TCP_ECN_STATE_NONE)
		return 0;

	/* Counts the CE marks. */
	ce = field == PACKET_BUF_ECN_CE;
	if (ce)
		endpoint->tcp.counters.ce_in += segments;

	/* RFC 3168: CWR ends ECE, a CE starts it again. */
	if (endpoint->tcp.ecn_on == TCP_ECN_STATE_CLASSIC) {
		if ((flags & TCP_CWR) != 0)
			atomic_store_release(&endpoint->tcp.ecn_ece, 0);

		/* A CE mark turns ECE on. */
		if (ce)
			atomic_store_release(&endpoint->tcp.ecn_ece, 1);

		/* Succeeded: classic ECN never acknowledges at once. */
		return 0;
	}

	/* Accurate ECN: the packet and its payload counted by their codepoint. */
	if (ce) {
		(void)atomic_fetch_add_relaxed(&endpoint->tcp.ecn_r_cep, segments);
		(void)atomic_fetch_add_relaxed(&endpoint->tcp.ecn_r_ceb, (unsigned)payload);
		endpoint->tcp.ecn_bytes_ce += (uint32_t)payload;
		endpoint->tcp.ecn_ce_unacked += segments;
	} else if (field == PACKET_BUF_ECN_ECT0) {
		(void)atomic_fetch_add_relaxed(&endpoint->tcp.ecn_r_e0b, (unsigned)payload);
		endpoint->tcp.ecn_bytes_e0 += (uint32_t)payload;
	} else if (field == PACKET_BUF_ECN_ECT1) {
		(void)atomic_fetch_add_relaxed(&endpoint->tcp.ecn_r_e1b, (unsigned)payload);
		endpoint->tcp.ecn_bytes_e1 += (uint32_t)payload;
	}

	/* A data segment marked CE after one that was not. */
	now = 0;
	if (ce && payload != 0 && endpoint->tcp.ecn_last_ce == 0)
		now = 1;

	/* Remembers whether the last packet carried CE. */
	endpoint->tcp.ecn_last_ce = (uint8_t)ce;

	/* Two marks with data not yet acknowledged, three without. */
	marks = TCP_ACCECN_ACK_MARKS;
	if (payload != 0 || endpoint->tcp.ack_owed != 0)
		marks = TCP_ACCECN_ACK_MARKS_DATA;

	/* Enough marks make it acknowledge now. */
	if (endpoint->tcp.ecn_ce_unacked >= marks)
		now = 1;

	/* Succeeded: whether to acknowledge at once. */
	return now;
}

/*
 * Takes an acknowledgement's ECN feedback into the sender: ECE under RFC
 * 3168 (section 6.1.2), or under Accurate ECN the ACE counter and the
 * option's fields (have, TCP_ACCECN_HAVE_*, in fields: EE0B, ECEB,
 * EE1B), for an acknowledgement that delivered data (delivered bytes):
 * one that delivered none may be one overtaken on the way (RFC 9768
 * appendix A.1).  ACE that may have wrapped over the packets delivered is
 * read the safe way unless the option's CE bytes show the small count
 * right (section 3.2.2.5.2, appendix A.2).  Marks are answered, once a
 * round trip.  The caller holds the socket lock.
 */
static void
tcp_ecn_ack_locked(
	struct tcp_endpoint *endpoint,
	uint8_t flags,
	unsigned ace,
	uint32_t delivered,
	unsigned have,
	const uint32_t *fields)
{
	uint32_t delta_ceb;
	uint32_t packets;
	uint32_t safe;
	uint32_t delta;
	uint32_t mss;
	int use_safe;
	int reacted;

	/* RFC 3168: ECE is answered, and an answer counts as the marks it reports. */
	if (endpoint->tcp.ecn_on == TCP_ECN_STATE_CLASSIC) {
		if ((flags & TCP_ECE) == 0)
			return;

		/* Reacts once to an ECE. */
		reacted = tcp_ecn_react_locked(endpoint);
		if (reacted)
			endpoint->tcp.counters.ce_delivered++;

		/* Classic ECN is done. */
		return;
	}

	/* Accurate ECN, from an acknowledgement that delivered data. */
	if (endpoint->tcp.ecn_on != TCP_ECN_STATE_ACCURATE || delivered == 0)
		return;

	/* The option's byte counters, each by its least step forward modulo 2^24 (appendix A.1). */
	delta_ceb = 0;
	if (have != 0)
		endpoint->tcp.ecn_option_seen = 1;

	/* Moves the ECT(0) byte counter forward. */
	if ((have & TCP_ACCECN_HAVE_E0B) != 0)
		endpoint->tcp.ecn_s_e0b += (fields[0] - endpoint->tcp.ecn_s_e0b) & TCP_ACCECN_FIELD_MASK;

	/* Moves the CE byte counter forward. */
	if ((have & TCP_ACCECN_HAVE_CEB) != 0) {
		delta_ceb = (fields[1] - endpoint->tcp.ecn_s_ceb) & TCP_ACCECN_FIELD_MASK;
		endpoint->tcp.ecn_s_ceb += delta_ceb;
	}

	/* The ECT(1) byte count moves by the same wrapped step. */
	if ((have & TCP_ACCECN_HAVE_E1B) != 0)
		endpoint->tcp.ecn_s_e1b += (fields[2] - endpoint->tcp.ecn_s_e1b) & TCP_ACCECN_FIELD_MASK;

	/* The least step of ACE, and the packets the acknowledgement delivered. */
	delta = (ace - endpoint->tcp.ecn_s_cep) & TCP_ACE_MASK;
	mss = tcp_segment_size_locked(endpoint);
	packets = (delivered + mss - 1U) / mss;

	/*
	 * Over more packets than ACE counts, it may have wrapped: the safe
	 * reading assumes the most marks the packets allow, unless the
	 * option's CE bytes say the least is right (appendix A.2.2, with
	 * Linux's reading of no CE bytes).
	 */
	safe = delta;
	if (packets > TCP_ACE_MASK)
		safe = packets - ((packets - delta) & TCP_ACE_MASK);

	/* Starts from the safe reading. */
	use_safe = 1;
	if (endpoint->tcp.ecn_option_seen != 0 && (have & TCP_ACCECN_HAVE_CEB) != 0) {
		if (delta_ceb == 0) {
			/* No CE bytes: the least is right. */
			use_safe = 0;
		} else if (delta_ceb <= delta * mss && delta_ceb < safe * mss / 2U) {
			/* CE bytes the least count of segments holds, too few for the most. */
			use_safe = 0;
		}
	}

	/* The safe reading replaces the step when the counts do not decide otherwise. */
	if (use_safe)
		delta = safe;

	/* The marks counted, and answered. */
	endpoint->tcp.ecn_s_cep += delta;
	if (delta == 0)
		return;

	/* Counts the marks delivered. */
	endpoint->tcp.counters.ce_delivered += delta;
	if (endpoint->tcp.ecn_respond != 0)
		(void)tcp_ecn_react_locked(endpoint);
}

/*
 * Answers ECN marks the peer reported (RFC 3168 section 6.1.2, RFC 9768
 * section 3.1.5): at most once a round trip, the window cut as for a loss
 * (Reno halves it, CUBIC by its beta, PRR spreading the cut with SACK),
 * nothing resent, HyStart++ ended, and under RFC 3168 CWR owed on the
 * next new data.  BBR takes it as a loss in its round only.  Marks within
 * a loss recovery, whose cut is made, keep that cut from being undone:
 * they show the congestion real.  net.tcpstats counts the cut.  Reports
 * whether the window was cut.  The caller holds the socket lock.
 */
static int
tcp_ecn_react_locked(
	struct tcp_endpoint *endpoint)
{
	uint32_t sent_end;
	uint32_t flight;
	uint32_t mss;
	int before;

	/* Within a loss recovery, or F-RTO's check: no undo. */
	if (endpoint->tcp.recovery != 0 || endpoint->tcp.frto_state != 0) {
		endpoint->tcp.ecn_no_undo = 1;
		endpoint->tcp.undo_on = 0;
		endpoint->tcp.eifel_state = TCP_EIFEL_NONE;
		return 0;
	}

	/* Once a round trip: not before what was sent at the last cut is acknowledged. */
	if (endpoint->tcp.ecn_recover_set != 0) {
		before = tcp_sequence_before(endpoint->tcp.send_unacknowledged, endpoint->tcp.ecn_recover);
		if (before)
			return 0;
	}

	/* A connection not yet sending has no window to cut. */
	if (endpoint->tcp.cwnd == 0)
		return 0;

	/* The cut's round trip, counted. */
	sent_end = tcp_sent_end_locked(endpoint);
	flight = sent_end - endpoint->tcp.send_unacknowledged;
	endpoint->tcp.ecn_recover = sent_end;
	endpoint->tcp.ecn_recover_set = 1;
	endpoint->tcp.counters.ecn_cuts++;
	if (endpoint->tcp.ecn_on == TCP_ECN_STATE_CLASSIC)
		endpoint->tcp.ecn_cwr = 1;

	/* BBR: a loss signal of the round, judged by nothing in particular. */
	if (endpoint->tcp.cc == TCP_CC_BBR) {
		mss = tcp_segment_size_locked(endpoint);
		tcp_bbr_lost(&endpoint->tcp.bbr, mss, flight, 0, 0, endpoint->tcp.sack_on != 0, endpoint->tcp.rs_delivered,
			     0, tcp_now_us64());
		return 1;
	}

	/* The window cut as for a loss, which ends HyStart++. */
	tcp_cwnd_loss_locked(endpoint, 0, 0);
	endpoint->tcp.undo_on = 0;
	endpoint->tcp.eifel_state = TCP_EIFEL_NONE;

	/* With SACK, PRR spreads the cut over the round trip (RFC 6937), which ends at ecn_recover. */
	if (endpoint->tcp.sack_on != 0) {
		endpoint->tcp.prr_on = 1;
		endpoint->tcp.prr_recover_fs = flight;
		endpoint->tcp.prr_delivered = 0;
		endpoint->tcp.prr_out = 0;
		endpoint->tcp.prr_pipe = tcp_sack_pipe_locked(endpoint);

		/* Nothing is allowed yet: the PRR step of this acknowledgement allows it. */
		endpoint->tcp.cwnd = endpoint->tcp.prr_pipe;
	}

	/* Succeeded: the window is cut. */
	return 1;
}

/*
 * Reads a segment's Accurate ECN option (RFC 9768 section 3.2.3): its
 * fields into fields[0] (EE0B), fields[1] (ECEB) and fields[2] (EE1B),
 * reporting those it carries (TCP_ACCECN_HAVE_*, 0 for no option), whole
 * 3-byte fields only; *sack says the segment carries SACK blocks.
 */
static unsigned
tcp_accecn_option(
	const struct tcp_wire *tcp,
	size_t header_length,
	uint32_t *fields,
	int *sack)
{
	const uint8_t *options;
	const uint8_t *field;
	size_t length;
	size_t count;
	size_t index;
	size_t at;
	unsigned have;
	unsigned slot;
	uint8_t kind;
	uint8_t size;

	/* The options between the fixed header and the data. */
	options = (const uint8_t *)(tcp + 1);
	length = header_length - sizeof(*tcp);
	have = 0;
	*sack = 0;

	/* Each option in turn until the options end. */
	at = 0;
	while (at < length) {
		kind = options[at];

		/* The end of the options. */
		if (kind == TCP_OPTION_END)
			break;

		/* A padding byte is a single byte long. */
		if (kind == TCP_OPTION_NOP) {
			at++;
			continue;
		}

		/* An option with a length: one that does not fit ends the list. */
		if (at + 1U >= length)
			break;

		/* Reads the option's length. */
		size = options[at + 1U];

		/* A length too short or running past the options ends the list. */
		if (size < 2U || at + size > length)
			break;

		/* SACK blocks. */
		if (kind == TCP_OPTION_SACK && size > 2U)
			*sack = 1;

		/* The Accurate ECN option: its whole fields in their order (order 1 has EE1B first). */
		if (kind == TCP_OPTION_ACCECN0 || kind == TCP_OPTION_ACCECN1) {
			count = ((size_t)size - 2U) / 3U;
			if (count > 3U)
				count = 3U;

			/* Takes each field of the option. */
			for (index = 0; index < count; index++) {
				field = options + at + 2U + 3U * index;
				slot = (unsigned)index;
				if (kind == TCP_OPTION_ACCECN1 && index != 1U)
					slot = 2U - (unsigned)index;

				/* Reads the three-byte field. */
				fields[slot] = ((uint32_t)field[0] << 16) | ((uint32_t)field[1] << 8) | field[2];
				have |= 1U << slot;
			}
		}

		/* Any other option is skipped by its length. */
		at += size;
	}

	/* Succeeded: the fields carried. */
	return have;
}

/*
 * Gives the data in flight as the rate estimation and BBR count it: what
 * was sent and not acknowledged, less what the peer reported held.  The
 * caller holds the socket lock.
 */
static uint32_t
tcp_rate_in_flight_locked(
	const struct tcp_endpoint *endpoint)
{
	uint32_t flight;

	/* The sequence space sent and not acknowledged, less the SACKed bytes. */
	flight = tcp_sent_end_locked(endpoint) - endpoint->tcp.send_unacknowledged;
	if (flight > endpoint->tcp.sacked_bytes)
		flight -= endpoint->tcp.sacked_bytes;
	else
		flight = 0;

	/* Succeeded: what is in flight. */
	return flight;
}

/*
 * Takes a sending (the first, or any resend) into the delivery rate
 * estimation (draft-ietf-ccwg-bbr section 4.1.2.2, OnPacketSent): a
 * flight that starts with nothing before it starts the intervals, and
 * the entry keeps what was delivered, in flight and lost then.  Under BBR
 * the sending is BBR's too (OnTransmit).  entry->sent_us is the time it
 * went.  The caller holds the socket lock.
 */
static void
tcp_rate_sent_locked(
	struct tcp_endpoint *endpoint,
	struct tcp_pending *entry)
{
	uint32_t in_flight;
	uint32_t before;

	/* What is in flight with the entry, and before it. */
	in_flight = tcp_rate_in_flight_locked(endpoint);
	before = 0;
	if (in_flight > entry->length)
		before = in_flight - entry->length;

	/* Nothing in flight before it: the intervals start now. */
	if (before == 0) {
		endpoint->tcp.rs_first_sent_us = entry->sent_us;
		endpoint->tcp.rs_delivered_us = entry->sent_us;
	}

	/* What the entry keeps. */
	entry->rs_first_sent_us = endpoint->tcp.rs_first_sent_us;
	entry->rs_delivered_us = endpoint->tcp.rs_delivered_us;
	entry->rs_delivered = endpoint->tcp.rs_delivered;
	entry->rs_app_limited = (uint8_t)(endpoint->tcp.rs_app_limited != 0);
	entry->rs_in_flight = in_flight;
	entry->rs_lost = endpoint->tcp.rs_lost;

	/* BBR's restart from idle. */
	if (endpoint->tcp.cc == TCP_CC_BBR)
		tcp_bbr_transmit(&endpoint->tcp.bbr, before, endpoint->tcp.rs_app_limited != 0, tcp_now_us64());
}

/*
 * Takes a segment newly delivered, cumulatively or by SACK, into the
 * delivery rate estimation (draft-ietf-ccwg-bbr section 4.1.2.3,
 * UpdateRateSample): the delivered count and time move on, and the
 * newest segment the acknowledgement delivered makes its sample, whose
 * round trip it also gives unless it was resent (Karn).  now_us is the
 * TCP clock.  The caller holds the socket lock.
 */
static void
tcp_rate_delivered_locked(
	struct tcp_endpoint *endpoint,
	const struct tcp_pending *entry,
	uint32_t now_us)
{
	int32_t later;
	int newest;

	/* The delivered count and time. */
	endpoint->tcp.rs_delivered += entry->length;
	endpoint->tcp.rs_delivered_us = now_us;

	/* The newest segment delivered by this acknowledgement (IsNewestPacket, ties to the later one). */
	newest = 1;
	if (endpoint->tcp.rs_have_sample != 0) {
		later = (int32_t)(entry->sent_us - endpoint->tcp.rs_first_sent_us);
		if (later < 0)
			newest = 0;
	}

	/* A segment sent before the sample's first one is not newer, and leaves the sample as it is. */
	if (!newest)
		return;

	/* The sample from it. */
	endpoint->tcp.rs_have_sample = 1;
	endpoint->tcp.rs_prior_delivered = entry->rs_delivered;
	endpoint->tcp.rs_prior_us = entry->rs_delivered_us;
	endpoint->tcp.rs_sample_app_limited = entry->rs_app_limited;
	endpoint->tcp.rs_send_elapsed_us = entry->sent_us - entry->rs_first_sent_us;
	endpoint->tcp.rs_ack_elapsed_us = now_us - entry->rs_delivered_us;
	endpoint->tcp.rs_tx_in_flight = entry->rs_in_flight;
	endpoint->tcp.rs_lost_at_send = entry->rs_lost;
	endpoint->tcp.rs_newest_sent_us = entry->sent_us;
	endpoint->tcp.rs_first_sent_us = entry->sent_us;

	/* Its round trip, at least a microsecond, when it went once. */
	endpoint->tcp.ack_rtt_us = 0;
	if (entry->retransmitted == 0) {
		endpoint->tcp.ack_rtt_us = now_us - entry->sent_us;
		if (endpoint->tcp.ack_rtt_us == 0)
			endpoint->tcp.ack_rtt_us = 1;
	}
}

/*
 * Takes a segment the loss detection has just marked lost into the rate
 * estimation (C.lost) and, under BBR, into its model
 * (draft-ietf-ccwg-bbr section 5.5.10.2, HandleLostPacket).  The caller
 * holds the socket lock.
 */
static void
tcp_rate_lost_locked(
	struct tcp_endpoint *endpoint,
	const struct tcp_pending *entry)
{
	/* The data lost so far, and by this acknowledgement. */
	endpoint->tcp.rs_lost += entry->length;
	endpoint->tcp.ack_newly_lost += entry->length;

	/* BBR judges it against what was in flight and lost when it went. */
	if (endpoint->tcp.cc == TCP_CC_BBR) {
		tcp_bbr_lost(&endpoint->tcp.bbr,
			     entry->length,
			     entry->rs_in_flight,
			     endpoint->tcp.rs_lost - entry->rs_lost,
			     entry->rs_app_limited,
			     endpoint->tcp.sack_on != 0,
			     endpoint->tcp.rs_delivered,
			     endpoint->tcp.recovery != 0,
			     tcp_now_us64());
	}
}

/*
 * Marks the sending application-limited when it has run out of data
 * (draft-ietf-ccwg-bbr section 4.1.2.4, CheckIfApplicationLimited):
 * nothing unsent, less in flight than the window, and no loss being
 * repaired.  The samples of the data sent until then is delivered say
 * so.  The caller holds the socket lock.
 */
static void
tcp_rate_check_app_limited_locked(
	struct tcp_endpoint *endpoint)
{
	uint32_t in_flight;

	/* Data waits, or a loss is repaired. */
	if (endpoint->tcp.send_unsent != 0 || endpoint->tcp.recovery != 0)
		return;

	/* The window is full. */
	in_flight = tcp_rate_in_flight_locked(endpoint);
	if (in_flight >= endpoint->tcp.cwnd)
		return;

	/* Limited until what is in flight is delivered (MarkConnectionAppLimited). */
	endpoint->tcp.rs_app_limited = endpoint->tcp.rs_delivered + in_flight;
	if (endpoint->tcp.rs_app_limited == 0)
		endpoint->tcp.rs_app_limited = 1;
}

/*
 * Finishes an acknowledgement's rate sample (draft-ietf-ccwg-bbr section
 * 4.1.2.3, GenerateRateSample) and, under BBR, hands it to the model,
 * whose window and pacing rate the connection then takes (UpdateOnACK).
 * prior_delivered is the delivered count before the acknowledgement.  The
 * rate is 0 when the interval was shorter than the least round trip.  The
 * random value BBR draws its probing times from is a hash of the clock and
 * the counts, which needs no secrecy.  The caller holds the socket lock.
 */
static void
tcp_rate_ack_locked(
	struct tcp_endpoint *endpoint,
	uint64_t prior_delivered)
{
	struct tcp_bbr_sample sample;
	uint64_t now_us;
	uint32_t interval;
	uint32_t in_flight;
	uint32_t newly_acked;

	/* The application-limited time ends once its data is delivered. */
	if (endpoint->tcp.rs_app_limited != 0 && endpoint->tcp.rs_delivered > endpoint->tcp.rs_app_limited)
		endpoint->tcp.rs_app_limited = 0;

	/* Only BBR takes the sample, from an acknowledgement that delivered or lost data. */
	if (endpoint->tcp.cc != TCP_CC_BBR)
		return;

	/* Counts what the acknowledgement delivered. */
	newly_acked = (uint32_t)(endpoint->tcp.rs_delivered - prior_delivered);
	if (endpoint->tcp.rs_have_sample == 0 && endpoint->tcp.ack_newly_lost == 0 && newly_acked == 0)
		return;

	/* The rate over the longer of the sending and acknowledging intervals. */
	kern_memset(&sample, 0, sizeof(sample));
	if (endpoint->tcp.rs_have_sample != 0) {
		interval = endpoint->tcp.rs_send_elapsed_us;
		if (endpoint->tcp.rs_ack_elapsed_us > interval)
			interval = endpoint->tcp.rs_ack_elapsed_us;

		/* Fills the rate from the sample. */
		sample.has_rate = 1;
		sample.prior_delivered = endpoint->tcp.rs_prior_delivered;
		sample.delivered = endpoint->tcp.rs_delivered - endpoint->tcp.rs_prior_delivered;
		sample.tx_in_flight = endpoint->tcp.rs_tx_in_flight;
		sample.lost = endpoint->tcp.rs_lost - endpoint->tcp.rs_lost_at_send;
		sample.app_limited = endpoint->tcp.rs_sample_app_limited;
		if (interval != 0 && interval >= endpoint->tcp.rack_min_rtt_us)
			sample.rate = sample.delivered * 1000000U / interval;
	}

	/* The rest of the acknowledgement and the connection. */
	now_us = tcp_now_us64();
	in_flight = tcp_rate_in_flight_locked(endpoint);
	sample.rtt_us = endpoint->tcp.ack_rtt_us;
	sample.delivered_total = endpoint->tcp.rs_delivered;
	sample.newly_acked = newly_acked;
	sample.newly_lost = endpoint->tcp.ack_newly_lost;
	sample.inflight = in_flight;
	sample.cwnd = endpoint->tcp.cwnd;
	sample.mss = tcp_segment_size_locked(endpoint);
	sample.random = (uint32_t)((now_us ^ (endpoint->tcp.rs_delivered << 7)) * 0x9e3779b1U);
	sample.cwnd_limited = (uint8_t)(endpoint->tcp.cwnd_limited != 0);
	sample.in_recovery = (uint8_t)(endpoint->tcp.recovery != 0);
	sample.sack = (uint8_t)(endpoint->tcp.sack_on != 0);

	/* The model, then the window and rate it gives. */
	tcp_bbr_ack(&endpoint->tcp.bbr, &sample, now_us);
	endpoint->tcp.cwnd = endpoint->tcp.bbr.cwnd;
	if (endpoint->tcp.cwnd > TCP_CWND_MAX)
		endpoint->tcp.cwnd = TCP_CWND_MAX;

	/* ProbeRTT asks the sending to count as application-limited. */
	if (endpoint->tcp.bbr.mark_app_limited != 0) {
		endpoint->tcp.rs_app_limited = endpoint->tcp.rs_delivered + in_flight;
		if (endpoint->tcp.rs_app_limited == 0)
			endpoint->tcp.rs_app_limited = 1;
	}

	/* The send buffer follows the window. */
	tcp_send_auto_locked(endpoint);
}

/*
 * Starts BBR on a connection that is sending (draft-ietf-ccwg-bbr section
 * 5.2.1, OnInit), from its window and smoothed round trip; one that is not
 * yet sending starts when it does.  The caller holds the socket lock.
 */
static void
tcp_bbr_start_locked(
	struct tcp_endpoint *endpoint)
{
	uint32_t srtt_us;

	/* Not yet sending. */
	if (endpoint->tcp.cwnd == 0)
		return;

	/* The model from the window, and the round trip if there is one. */
	srtt_us = 0;
	if (endpoint->tcp.rtt_samples != 0)
		srtt_us = endpoint->tcp.srtt_us;

	/* Starts BBR from the window and the smoothed round trip. */
	tcp_bbr_init(&endpoint->tcp.bbr, endpoint->tcp.cwnd, srtt_us, tcp_now_us64());
	endpoint->tcp.bbr.mss = tcp_segment_size_locked(endpoint);
	endpoint->tcp.pace_set = 0;
}
