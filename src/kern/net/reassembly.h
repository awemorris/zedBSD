/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reassembly of fragmented IP datagrams (reassembly.c), shared by the
 * IP families.  A family parses its own fragments, hands each one here
 * with the key of its datagram, and answers its own ICMP errors; the
 * records, their bounds, the pieces' order and the whole packet are kept
 * here.  Private to the network implementation.
 */

#ifndef KERN_KERN_NET_REASSEMBLY_H
#define KERN_KERN_NET_REASSEMBLY_H

#include "kern/net/packet-buf.h"

#include <stddef.h>
#include <stdint.h>

struct net_device;

/* The largest reassembled IP packet, its header included: what one packet holds after the headroom, and at most 65535. */
#if PACKET_BUF_MAX_STORAGE_SIZE - PACKET_BUF_DEFAULT_HEADROOM > 65535U
#define REASSEMBLY_LARGEST		65535U
#else
#define REASSEMBLY_LARGEST		(PACKET_BUF_MAX_STORAGE_SIZE - PACKET_BUF_DEFAULT_HEADROOM)
#endif

/* The largest reassembled TCP segment's packet: what a standard packet holds after the headroom. */
#define REASSEMBLY_TCP_LARGEST		(PACKET_BUF_STORAGE_SIZE - PACKET_BUF_DEFAULT_HEADROOM)

/*
 * The bounds, in all and for one source (the family and the source address,
 * whatever the device): the records, the fragments one record keeps, the
 * fragments kept and the jumbo packets among them (half of those the
 * drivers' receive does not keep back).  A source holds no more than half
 * of the records and of the fragments (64 fragments at least), so that one
 * sender cannot keep the others out.  64 fragments carry a 65535-byte
 * datagram at any common MTU (45 at 1500 bytes).  A build with a small
 * packet pool keeps at least 64 fragments; one whose pool came out short at
 * boot keeps the same bounds, and a fragment then fails for want of a
 * packet.  A 32-bit board's small pool reassembles what two standard
 * packets carry.
 */
#if PACKET_BUF_JUMBO_COUNT != 0
#define REASSEMBLY_RECORDS		64U
#define REASSEMBLY_RECORDS_SOURCE	32U
#define REASSEMBLY_PIECES		64U
#if PACKET_BUF_POOL_COUNT / 16U < 64U
#define REASSEMBLY_HELD			64U
#else
#define REASSEMBLY_HELD			(PACKET_BUF_POOL_COUNT / 16U)
#endif
#if REASSEMBLY_HELD / 2U < 64U
#define REASSEMBLY_HELD_SOURCE		64U
#else
#define REASSEMBLY_HELD_SOURCE		(REASSEMBLY_HELD / 2U)
#endif
#define REASSEMBLY_HELD_JUMBO		((PACKET_BUF_JUMBO_COUNT - PACKET_BUF_JUMBO_RESERVE) / 2U)
#else
#define REASSEMBLY_RECORDS		2U
#define REASSEMBLY_RECORDS_SOURCE	2U
#define REASSEMBLY_PIECES		4U
#define REASSEMBLY_HELD			4U
#define REASSEMBLY_HELD_SOURCE		4U
#define REASSEMBLY_HELD_JUMBO		0U
#endif

/*
 * What one IP family tells the reassembly about its datagrams: how long one
 * is waited for from its first fragment, how long the fragments of one that
 * was thrown away go on being thrown away, the header assumed until the
 * offset-zero fragment arrives, and what is done with that fragment when a
 * datagram runs out of time (it takes the packet).  Constant; a key points
 * to the one of its family.
 */
struct reassembly_family {
	uint64_t timeout_ms;
	uint64_t dead_ms;
	size_t header_min;
	void (*timed_out)(struct packet_buf *first);
};

/*
 * What names one datagram.  An IPv4 address is in the first 4 bytes of
 * source and destination, the rest zero; IPv6 has no protocol (0).  The
 * device is compared, not referenced: the kept packets hold a reference.
 */
struct reassembly_key {
	const struct reassembly_family *family;
	const struct net_device *device;
	uint8_t source[16];
	uint8_t destination[16];
	uint32_t identification;
	uint8_t protocol;
};

/*
 * One fragment as its family found it.  The packet's data and length are
 * exactly the fragment's data, its l3_offset and l3_length name its IP
 * packet.  offset is where the data goes, more says that others follow,
 * ecn is the ECN field's value.  header_length (the header copied to the
 * whole packet), upper (the upper layer, for its size bound), quotable
 * (may be quoted in a Time Exceeded), next_header and field (IPv6, where
 * the input goes on) are used from the offset-zero fragment only.
 */
struct reassembly_fragment {
	struct packet_buf *packet;
	unsigned offset;
	int more;
	unsigned ecn;
	size_t header_length;
	uint8_t upper;
	int quotable;
	uint8_t next_header;
	size_t field;
};

/*
 * A datagram made whole: the packet (the offset-zero fragment's header and
 * all the data, its length fields and checksum still the fragment's), its
 * header's length, whether a piece met congestion, and what the offset-zero
 * fragment said for the input to go on.
 */
struct reassembly_whole {
	struct packet_buf *packet;
	size_t header_length;
	int congested;
	uint8_t next_header;
	size_t field;
};

/* Empties the records (the network core, after the packet pool). */
void reassembly_init(void);

/*
 * Takes a fragment into its datagram and always consumes its packet.
 * Returns 0 with *whole when it made the datagram whole, EINPROGRESS when
 * it was kept, EINVAL when it was dropped, or ENOBUFS when no packet for
 * the whole was had.
 */
int reassembly_input(const struct reassembly_key *key, const struct reassembly_fragment *fragment, uint64_t now_ms, struct reassembly_whole *whole);

/* Throws away the datagrams that ran out of time. */
void reassembly_timer_run(uint64_t now_ms);

/* Gives the time in milliseconds at which the first datagram runs out (0 for none). */
uint64_t reassembly_deadline(void);

/* Forgets the datagrams that came in on a device going away. */
void reassembly_purge_device(struct net_device *device);

#endif
