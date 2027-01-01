/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * IPv4 fragment reassembly (RFC 791 section 3.2, RFC 1122 section 3.3.2).
 *
 * The input hands every fragment of a datagram for this host here.  It is
 * checked and handed to the reassembly shared with IPv6 (reassembly.c),
 * which keeps the pieces, bounds them and makes the whole packet: the
 * offset-zero fragment's header, options included, then all the data.  Here
 * the header's total length, fragment field, congestion mark and checksum
 * are written again, and the input goes on with the whole datagram.
 *
 * A datagram is waited for 30 seconds from its first fragment (RFC 1122
 * allows 60 to 120; a shorter wait keeps the 16-bit identifications from
 * running into each other, RFC 4963).  One thrown away for an overlap stays
 * thrown away for 1 second only: the identifications come round again soon.
 * When a datagram runs out with its offset-zero fragment kept, its source
 * is told with a Time Exceeded (RFC 792).  A fragment with a bad length is
 * dropped without an error.
 */

#include "internal.h"
#include "reassembly.h"
#include "kern/net/packet-buf.h"
#include "kern/clock.h"
#include "wire.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>

/* The header without options. */
#define IPV4_FRAGMENT_HEADER_MIN	20U

/* The most bytes an IPv4 datagram's 16-bit total length counts, header included. */
#define IPV4_FRAGMENT_TOTAL_MAX		65535U

/* The ECN field's Congestion Experienced (RFC 3168 section 5). */
#define IPV4_FRAGMENT_ECN_CODE_CE	0x3U

/* How long a datagram's fragments are waited for, and how long a dead one's are thrown away. */
#define IPV4_FRAGMENT_TIMEOUT_MS	30000U
#define IPV4_FRAGMENT_DEAD_MS		1000U

/* Time Exceeded, fragment reassembly time exceeded (RFC 792). */
#define IPV4_FRAGMENT_TIME_EXCEEDED	11U
#define IPV4_FRAGMENT_TIME_EXCEEDED_CODE	1U

static void ipv4_fragment_timed_out(struct packet_buf *first);

/*
 * What the reassembly is told about an IPv4 datagram: 30 seconds, a dead one
 * kept 1 second, the header without options until the offset-zero fragment
 * comes, and a Time Exceeded for one that ran out.
 */
static const struct reassembly_family ipv4_fragment_family = {
	.timeout_ms = IPV4_FRAGMENT_TIMEOUT_MS,
	.dead_ms = IPV4_FRAGMENT_DEAD_MS,
	.header_min = IPV4_FRAGMENT_HEADER_MIN,
	.largest = IPV4_FRAGMENT_TOTAL_MAX,
	.timed_out = ipv4_fragment_timed_out,
};

/*
 * Takes a fragment whose data is *packet's IPv4 header and data, valid and
 * addressed to this host, with l3_offset and l3_length naming them.
 * Returns 0 with *packet the whole datagram (the old packet is gone), else
 * the packet was consumed: kept (EINPROGRESS) or dropped.
 */
int
ipv4_fragment_input(
	struct packet_buf **packet)
{
	const struct ipv4_wire *header;
	struct ipv4_wire *whole_header;
	struct reassembly_key key;
	struct reassembly_fragment arrival;
	struct reassembly_whole whole;
	struct packet_buf *arrived;
	uint64_t ticks;
	uint64_t now;
	uint16_t field;
	uint16_t total;
	uint16_t checksum;
	size_t header_length;
	size_t length;
	void *pulled;
	int trimmed;
	int error;

	/* The fragment's header, and what it says of its place. */
	arrived = *packet;
	header = (const struct ipv4_wire *)arrived->data;
	header_length = (size_t)(header->version_ihl & 0x0fU) * 4U;
	total = wire_get16(header->total_length);
	field = wire_get16(header->fragment);

	/* The frame's padding off the end, which would otherwise count as data. */
	trimmed = packet_buf_trim(arrived, total);
	if (trimmed != 0) {
		packet_buf_free(arrived);
		return EINVAL;
	}

	kern_memset(&arrival, 0, sizeof(arrival));
	arrival.packet = arrived;
	arrival.offset = (unsigned)(field & IPV4_WIRE_OFFSET_MASK) * 8U;

	/* More fragments follow this one when the flag says so. */
	if ((field & IPV4_WIRE_MORE_FRAGMENTS) != 0U)
		arrival.more = 1;

	/* No data, a fragment but the last that is not a multiple of eight, or one past 65535 bytes: dropped. */
	length = (size_t)total - header_length;
	if (length == 0U ||
	    (arrival.more && (length % 8U) != 0U) ||
	    header_length + arrival.offset + length > IPV4_FRAGMENT_TOTAL_MAX) {
		packet_buf_free(arrived);
		return EINVAL;
	}

	/* The key: the addresses, the identification and the protocol, on the device it came in on. */
	kern_memset(&key, 0, sizeof(key));
	key.family = &ipv4_fragment_family;
	key.device = arrived->device;
	kern_memcpy(key.source, header->source, sizeof(header->source));
	kern_memcpy(key.destination, header->destination, sizeof(header->destination));
	key.identification = wire_get16(header->identification);
	key.protocol = header->protocol;

	/* What the offset-zero fragment gives: its header, the upper layer, and that it may be quoted. */
	arrival.header_length = header_length;
	arrival.upper = header->protocol;
	arrival.quotable = 1;
	arrival.ecn = header->tos & PACKET_BUF_ECN_MASK;

	/* The packet's data made the fragment's data; the header stays in its storage. */
	pulled = packet_buf_pull(arrived, header_length);
	if (pulled == NULL) {
		packet_buf_free(arrived);
		return EINVAL;
	}

	/* The fragment joins its datagram, which may be whole now. */
	ticks = clock_ticks();
	now = kern_ticks_to_ms(ticks);
	error = reassembly_input(&key, &arrival, now, &whole);
	if (error != 0)
		return error;

	/* The whole datagram's header: its length, no fragment, any congestion, and a checksum of its own. */
	whole_header = (struct ipv4_wire *)whole.packet->data;
	wire_put16(whole_header->total_length, (uint16_t)whole.packet->length);
	wire_put16(whole_header->fragment, 0U);
	if (whole.congested)
		whole_header->tos |= IPV4_FRAGMENT_ECN_CODE_CE;
	wire_put16(whole_header->checksum, 0U);
	checksum = net_checksum(whole_header, whole.header_length);
	wire_put16(whole_header->checksum, checksum);
	whole.packet->flags |= PACKET_BUF_RX_CSUM_IPV4;

	/* Succeeded: the reassembled datagram. */
	*packet = whole.packet;
	return 0;
}

/* Tells the source of a datagram that ran out, quoting its offset-zero fragment (it consumes the packet). */
static void
ipv4_fragment_timed_out(
	struct packet_buf *first)
{
	/* The fragment's IPv4 header is still at l3_offset, where the error quotes from. */
	icmp_error(first, IPV4_FRAGMENT_TIME_EXCEEDED, IPV4_FRAGMENT_TIME_EXCEEDED_CODE);
}
