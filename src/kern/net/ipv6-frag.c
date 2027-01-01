/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * IPv6 fragment reassembly (RFC 8200 section 4.5).
 *
 * The input hands every packet with a fragment header here.  An atomic
 * fragment (offset 0, no more fragments) goes on at once, on its own
 * (RFC 6946).  Any other is checked and handed to the reassembly shared
 * with IPv4 (reassembly.c), which keeps the pieces, bounds them and makes
 * the whole packet: the offset-zero fragment's IPv6 header and
 * unfragmentable part, then the fragmentable part.  Here the Payload
 * Length is worked out again, the field that named the fragment header
 * names the next header instead, the merged congestion mark is written,
 * and the input walks on from there.
 *
 * A datagram is waited for 60 seconds from its first fragment, and one
 * thrown away for an overlap stays thrown away as long (RFC 5722).  When
 * a datagram runs out with its offset-zero fragment kept, that fragment is
 * quoted in a Time Exceeded (fragment reassembly time exceeded), unless it
 * is an ICMPv6 error message.  A fragment with a bad length is refused with
 * a Parameter Problem, and so is a first fragment whose header chain is
 * cut short (RFC 7112).
 */

#include "ipv6.h"

#include "kern/net/packet-buf.h"
#include "reassembly.h"
#include "wire.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>

/* The fragment header's length, and its offset and more-fragments bits. */
#define IPV6_FRAGMENT_HEADER_LENGTH	8U
#define IPV6_FRAGMENT_OFFSET_MASK	0xfff8U
#define IPV6_FRAGMENT_MORE		0x0001U

/* The largest payload length a reassembled packet may have. */
#define IPV6_FRAGMENT_PAYLOAD_MAX	65535U

/* Where the Payload Length is in the IPv6 header, and the Fragment Offset in the fragment header. */
#define IPV6_FRAGMENT_PAYLOAD_FIELD	4U
#define IPV6_FRAGMENT_OFFSET_FIELD	2U

/* How long a datagram's fragments are waited for (RFC 8200 section 4.5). */
#define IPV6_FRAGMENT_TIMEOUT_MS	60000U

/* The Time Exceeded code for a reassembly that ran out (RFC 4443 section 3.3). */
#define IPV6_FRAGMENT_TIME_EXCEEDED_CODE	1U

/* The smallest headers of the upper layers a first fragment must hold whole (RFC 7112 section 5). */
#define IPV6_FRAGMENT_UDP_HEADER	8U
#define IPV6_FRAGMENT_TCP_HEADER	20U
#define IPV6_FRAGMENT_ICMPV6_HEADER	4U
#define IPV6_FRAGMENT_PROTOCOL_TCP	6U
#define IPV6_FRAGMENT_PROTOCOL_UDP	17U

/*
 * The ECN field in the IPv6 header's second byte (the low two bits of the
 * traffic class), and Congestion Experienced (RFC 3168 section 5).
 */
#define IPV6_FRAGMENT_ECN_SHIFT		4U
#define IPV6_FRAGMENT_ECN_MASK		0x3U
#define IPV6_FRAGMENT_ECN_CODE_CE	0x3U

static void ipv6_fragment_timed_out(struct packet_buf *first);

/*
 * What the reassembly is told about an IPv6 datagram: 60 seconds, the dead
 * one kept as long, the IPv6 header until the offset-zero fragment comes,
 * the longest payload after that header, and a Time Exceeded for one that
 * ran out.
 */
static const struct reassembly_family ipv6_fragment_family = {
	.timeout_ms = IPV6_FRAGMENT_TIMEOUT_MS,
	.dead_ms = IPV6_FRAGMENT_TIMEOUT_MS,
	.header_min = IPV6_HEADER_LENGTH,
	.largest = IPV6_HEADER_LENGTH + IPV6_FRAGMENT_PAYLOAD_MAX,
	.timed_out = ipv6_fragment_timed_out,
};

static int ipv6_fragment_chain(const struct packet_buf *packet, size_t start, uint8_t next_header, uint8_t *upper, size_t *upper_offset);

/*
 * Takes a packet whose fragment header is at *offset, named by the byte
 * at *field (the packet's data its IPv6 header, at l3_offset).  Returns 0
 * with *packet the packet to walk on with, *next_header the header at the
 * fragmentable part's start, *offset where it is and *field the byte that
 * names it: the same packet past its fragment header for an atomic
 * fragment, or the reassembled datagram (*packet's old value is then gone).
 * Otherwise the packet was consumed (kept, dropped or answered with an
 * error) and an errno value says so: EINPROGRESS when kept.
 */
int
ipv6_fragment_input(
	struct packet_buf **packet,
	uint8_t *next_header,
	size_t *offset,
	size_t *field)
{
	const struct ipv6_fragment_wire *fragment;
	const struct ipv6_wire *header;
	struct ipv6_wire *whole_header;
	struct reassembly_key key;
	struct reassembly_fragment arrival;
	struct reassembly_whole whole;
	struct packet_buf *arrived;
	uint8_t *data;
	uint64_t now;
	uint16_t offset_flags;
	size_t data_start;
	size_t length;
	size_t start;
	size_t upper_offset;
	void *pulled;
	int error;

	/* The packet the walk has reached. */
	arrived = *packet;

	/* The fragment header whole. */
	if (*offset + IPV6_FRAGMENT_HEADER_LENGTH > arrived->length) {
		packet_buf_free(arrived);
		return EINVAL;
	}

	/* Its offset and its flags (the reserved bits are not looked at). */
	fragment = (const struct ipv6_fragment_wire *)(arrived->data + *offset);
	offset_flags = wire_get16(fragment->offset_flags);
	kern_memset(&arrival, 0, sizeof(arrival));
	arrival.packet = arrived;
	arrival.offset = offset_flags & IPV6_FRAGMENT_OFFSET_MASK;

	/* More fragments follow this one when the flag says so. */
	if ((offset_flags & IPV6_FRAGMENT_MORE) != 0U)
		arrival.more = 1;

	/* Where the fragment header is, what it names, and the fragment's data after it. */
	start = *offset;
	arrival.header_length = start;
	arrival.field = *field;
	arrival.next_header = fragment->next_header;
	arrival.upper = fragment->next_header;
	arrival.quotable = 1;
	kern_memset(&key, 0, sizeof(key));
	key.identification = wire_get32(fragment->identification);
	data_start = start + IPV6_FRAGMENT_HEADER_LENGTH;
	length = arrived->length - data_start;

	/* An atomic fragment is the whole packet: it goes on alone, past its fragment header (RFC 6946). */
	if (arrival.offset == 0U && !arrival.more) {
		*next_header = arrival.next_header;
		*field = start;
		*offset = data_start;
		return 0;
	}

	/* A fragment that is not the last is a multiple of eight bytes long: a Parameter Problem at the Payload Length. */
	if (arrival.more && (length % 8U) != 0U) {
		icmp6_error(arrived, ICMP6_PARAMETER_PROBLEM, ICMP6_PARAMETER_HEADER, IPV6_FRAGMENT_PAYLOAD_FIELD);
		return EINVAL;
	}

	/* A fragment that would make the payload longer than 65535 bytes: a Parameter Problem at its Fragment Offset. */
	if ((start - IPV6_HEADER_LENGTH) + arrival.offset + length > IPV6_FRAGMENT_PAYLOAD_MAX) {
		icmp6_error(arrived, ICMP6_PARAMETER_PROBLEM, ICMP6_PARAMETER_HEADER, (uint32_t)(start + IPV6_FRAGMENT_OFFSET_FIELD));
		return EINVAL;
	}

	/* A fragment with no data that is not the last carries nothing. */
	if (arrival.more && length == 0U) {
		packet_buf_free(arrived);
		return EINVAL;
	}

	/*
	 * The first fragment holds the whole header chain, up to the upper
	 * layer's header: refused with a Parameter Problem (RFC 7112), or
	 * dropped when it nests another fragment header.
	 */
	if (arrival.offset == 0U) {
		error = ipv6_fragment_chain(arrived, data_start, arrival.next_header, &arrival.upper, &upper_offset);
		if (error == EINVAL) {
			icmp6_error(arrived, ICMP6_PARAMETER_PROBLEM, ICMP6_PARAMETER_FIRST_FRAGMENT, 0U);
			return EINVAL;
		}

		/* A header chain that nests another fragment header is dropped. */
		if (error != 0) {
			packet_buf_free(arrived);
			return EINVAL;
		}

		/* A first fragment that starts an ICMPv6 error message is never quoted in another error (RFC 4443 section 2.4). */
		if (arrival.upper == IPV6_NEXT_ICMPV6 && arrived->data[upper_offset] < 128U)
			arrival.quotable = 0;
	}

	/* The key's addresses, and the ECN codepoint the fragment came with. */
	header = (const struct ipv6_wire *)arrived->data;
	key.family = &ipv6_fragment_family;
	key.device = arrived->device;
	kern_memcpy(key.source, header->source, 16U);
	kern_memcpy(key.destination, header->destination, 16U);
	arrival.ecn = (header->version_class_flow[1] >> IPV6_FRAGMENT_ECN_SHIFT) & IPV6_FRAGMENT_ECN_MASK;

	/* The packet's data made the fragment's data; the IPv6 header stays in its storage. */
	pulled = packet_buf_pull(arrived, data_start);
	if (pulled == NULL) {
		packet_buf_free(arrived);
		return EINVAL;
	}

	/* The fragment joins its datagram, which may be whole now. */
	now = ipv6_now_ms();
	error = reassembly_input(&key, &arrival, now, &whole);
	if (error != 0)
		return error;

	/* The whole packet's Payload Length, the next header the fragment header named, and any congestion. */
	data = whole.packet->data;
	whole_header = (struct ipv6_wire *)data;
	wire_put16(whole_header->payload_length, (uint16_t)(whole.packet->length - IPV6_HEADER_LENGTH));
	data[whole.field] = whole.next_header;
	if (whole.congested)
		whole_header->version_class_flow[1] |= (uint8_t)(IPV6_FRAGMENT_ECN_CODE_CE << IPV6_FRAGMENT_ECN_SHIFT);

	/* Succeeded: the reassembled packet, walked on from its fragmentable part. */
	*packet = whole.packet;
	*next_header = whole.next_header;
	*field = whole.field;
	*offset = whole.header_length;
	return 0;
}

/* Quotes the offset-zero fragment of a datagram that ran out in a Time Exceeded (it consumes the packet). */
static void
ipv6_fragment_timed_out(
	struct packet_buf *first)
{
	/* The fragment's IPv6 header is still at l3_offset, where the error quotes from. */
	icmp6_error(first, ICMP6_TIME_EXCEEDED, IPV6_FRAGMENT_TIME_EXCEEDED_CODE, 0U);
}

/*
 * Tells whether a first fragment holds its whole header chain, from the
 * next header after the fragment header at start: every extension header
 * the input walks (hop-by-hop, routing, destination options) whole, and
 * the upper layer's smallest header (RFC 7112 section 5).  Sets the upper
 * layer and where its header starts.  Returns 0, EINVAL when the chain is
 * cut short, or ELOOP when it holds another fragment header.
 */
static int
ipv6_fragment_chain(
	const struct packet_buf *packet,
	size_t start,
	uint8_t next_header,
	uint8_t *upper,
	size_t *upper_offset)
{
	const struct ipv6_extension_wire *extension;
	size_t position;
	size_t length;
	size_t needed;

	/* Each extension header in turn, until the upper layer. */
	position = start;
	while (next_header == IPV6_NEXT_HOPOPTS ||
	    next_header == IPV6_NEXT_ROUTING ||
	    next_header == IPV6_NEXT_DSTOPTS ||
	    next_header == IPV6_NEXT_FRAGMENT) {
		/* A fragment header inside a fragment. */
		if (next_header == IPV6_NEXT_FRAGMENT)
			return ELOOP;

		/* The header's start in the fragment. */
		if (position + sizeof(*extension) > packet->length)
			return EINVAL;

		/* The header whole in the fragment. */
		extension = (const struct ipv6_extension_wire *)(packet->data + position);
		length = ((size_t)extension->length + 1U) * 8U;
		if (position + length > packet->length)
			return EINVAL;

		/* The next one. */
		next_header = extension->next_header;
		position += length;
	}

	/* The upper layer's smallest header. */
	needed = 0U;
	if (next_header == IPV6_FRAGMENT_PROTOCOL_UDP)
		needed = IPV6_FRAGMENT_UDP_HEADER;
	else if (next_header == IPV6_FRAGMENT_PROTOCOL_TCP)
		needed = IPV6_FRAGMENT_TCP_HEADER;
	else if (next_header == IPV6_NEXT_ICMPV6)
		needed = IPV6_FRAGMENT_ICMPV6_HEADER;

	/* The upper layer's header whole in the fragment. */
	if (position + needed > packet->length)
		return EINVAL;

	/* Succeeded: the chain is whole, and ends in this upper layer. */
	*upper = next_header;
	*upper_offset = position;
	return 0;
}
