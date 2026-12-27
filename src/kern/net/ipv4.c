/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * IPv4 input and output.
 *
 * Output resolves the route, builds a header without options, and hands the
 * packet to Ethernet with the next hop's hardware address: a sender that
 * waits resolves it first, any other leaves the packet with ARP, which holds
 * it until the next hop answers.  A datagram larger than the MTU is cut into
 * fragments (RFC 791 section 3.2); only a TCP segment carries DF, and one
 * too large is refused, as TCP cuts its segments to the path itself.
 *
 * Input validates the header, keeps only packets for a local or broadcast
 * address, waits for the fragments of a fragmented datagram (ipv4-frag.c),
 * and dispatches by protocol.
 *
 * With the boot token ipv4.gro=on, before a TCP segment goes to TCP, input
 * merges onto it the segments of the same flow that follow it in the network worker's input queue (GRO):
 * only frames that have already arrived, so nothing waits.  The merged
 * ones hang from the head's gro_next with their payload exposed, the
 * head's IP length counts them all, and TCP takes them as one or apart.
 * A segment merges only when nothing TCP reads differs from the head's but
 * its sequence number, length and a final PSH (ipv4_gro_follows).
 */

#include "kern/atomic.h"
#include "kern/boot.h"
#include "kern/klog.h"
#include "kern/net/ethernet.h"
#include "kern/net/inet-socket.h"
#include "kern/net/net-device.h"
#include "kern/net/packet-buf.h"
#include "kern/net/route.h"
#include "kern/platform.h"
#include "internal.h"
#include "wire.h"
#include <kern/kcrt.h>

#include <uapi/netinet.h>
#include <uapi/errno.h>

#define IPV4_HEADER_MIN 20U
/* The most bytes an IPv4 datagram's 16-bit total length counts, header included. */
#define IPV4_TOTAL_LENGTH_MAX 65535U
#define IPV4_PROTOCOL_MAX 8U

/* The least MTU a datagram is cut up for: the header and eight bytes of data. */
#define IPV4_FRAGMENT_MTU_MIN 28U

/*
 * GRO: the most segments one merged packet stands for, the TCP flags it
 * looks at (a head carries ACK and at most ECE and CWR besides, a merged
 * segment the same or that and PSH, which ends the packet), and the one
 * option layout it merges, NOP, NOP and timestamps.
 *
 * Values referenced: RFC 9293 section 3.1 (the flags); RFC 7323 appendix A
 * (the timestamps option's layout).
 */
#define IPV4_GRO_SEGMENTS_MAX 64U
#define IPV4_GRO_TCP_PSH 0x08U
#define IPV4_GRO_TCP_ACK 0x10U
#define IPV4_GRO_TCP_ECE 0x40U
#define IPV4_GRO_TCP_CWR 0x80U
#define IPV4_GRO_TCP_HEADER_MIN 20U
#define IPV4_GRO_TCP_HEADER_TIMESTAMPS 32U

/*
 * The boot token that turns GRO on; without it input merges nothing and
 * every segment goes to TCP alone.
 */
#define IPV4_GRO_TOKEN "ipv4.gro=on"

struct ipv4_protocol_entry {
	uint8_t protocol;
	ipv4_input_fn input;
};

/*
 * The flow GRO merges onto a received TCP segment: the head's IPv4 and TCP
 * headers, which a following segment must match, the sequence number it
 * must start at, and the IP length of the packet merged so far.
 */
struct ipv4_gro_flow {
	const struct ipv4_wire *ip;
	const struct tcp_wire *tcp;
	size_t tcp_header_length;
	uint32_t next_sequence;
	size_t total;
};

/*
 * Where a datagram goes and what its header says, the same for every
 * fragment of it.  through_arp: the packet is left with ARP, which holds it
 * while the next hop is resolved; else hardware is the next hop's address.
 */
struct ipv4_send {
	struct net_device *device;
	uint32_t source;
	uint32_t destination;
	uint32_t next_hop;
	uint8_t hardware[6];
	uint8_t protocol;
	uint16_t identification;
	int through_arp;
};

static struct ipv4_protocol_entry protocols[IPV4_PROTOCOL_MAX];
static unsigned protocol_count;

/*
 * The identifications of the datagrams sent: one count for those with DF,
 * which nothing reassembles, and one for those that may be fragmented, so
 * that TCP's pace does not bring theirs round sooner (RFC 6864 section 4).
 * Both are taken atomically, as senders run on several CPUs.
 */
static atomic_uint_t identification_whole;
static atomic_uint_t identification_fragmentable;

/*
 * Whether input merges TCP segments (GRO): 1 when the boot command line has
 * the token IPV4_GRO_TOKEN, 0 otherwise.
 *
 * ipv4_init writes it once, before the network worker thread exists, and
 * input only reads it, so it needs no lock.
 */
static int ipv4_gro_on;

static int ipv4_output_common(struct net_device *device, uint32_t destination, uint8_t protocol, uint32_t source, int source_given, int wait_for_neighbor, struct packet_buf *packet);
static uint16_t ipv4_identification_take(int fragmentable, unsigned count);
static int ipv4_send_fragments(const struct ipv4_send *send, unsigned mtu, struct packet_buf *packet);
static int ipv4_send_one(const struct ipv4_send *send, uint16_t fragment, struct packet_buf *packet);
static int ipv4_input(struct packet_buf *packet);
static int ipv4_accepts_destination(struct net_device *device, uint32_t destination);
static size_t ipv4_gro(struct packet_buf *packet, size_t total);
static int ipv4_gro_head(struct packet_buf *packet, size_t total, struct ipv4_gro_flow *flow);
static int ipv4_gro_options(const struct tcp_wire *tcp, size_t header_length);
static int ipv4_gro_follows(const uint8_t *network, size_t length, uint32_t packet_flags, void *context);
static void ipv4_header_checksum(struct net_device *device, struct packet_buf *packet, struct ipv4_wire *header);

/*
 * Registers the input function for an IP protocol number.
 */
int
ipv4_protocol_register(
	uint8_t protocol,
	ipv4_input_fn input)
{
	unsigned index;

	/* Rejects an empty protocol or a missing input function. */
	if (protocol == 0 || input == NULL)
		return EINVAL;

	/* Refuses a protocol that is already registered. */
	for (index = 0; index < protocol_count; index++) {
		if (protocols[index].protocol == protocol)
			return EEXIST;
	}

	/* Appends the protocol to the table. */
	if (protocol_count >= IPV4_PROTOCOL_MAX)
		return ENOSPC;
	protocols[protocol_count].protocol = protocol;
	protocols[protocol_count].input = input;
	protocol_count++;

	/* Reports the registration. */
	return 0;
}

/*
 * Sends a payload to an IPv4 destination without waiting for ARP.
 *
 * A packet for an unresolved next hop is held by ARP, which asks for the
 * next hop and sends it when the reply arrives.
 */
int
ipv4_output(
	struct net_device *device,
	uint32_t destination,
	uint8_t protocol,
	struct packet_buf *packet)
{
	int error;

	/* Reports why the send failed. */
	error = ipv4_output_common(device, destination, protocol, 0, 0, 0, packet);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Sends a payload to an IPv4 destination from the device's address the
 * caller has already looked up (TCP sums it into its pseudo-header), so
 * the output does not look it up again; no waiting for ARP.
 */
int
ipv4_output_sourced(
	struct net_device *device,
	uint32_t destination,
	uint8_t protocol,
	uint32_t source,
	struct packet_buf *packet)
{
	int error;

	/* Reports why the send failed. */
	error = ipv4_output_common(device, destination, protocol, source, 1, 0, packet);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Puts the checksum in a header just built, or leaves it to the device.
 *
 * A TCP segment that left its checksum to the device
 * (PACKET_BUF_TX_CSUM_TCP) leaves the header's too when the device the
 * frame goes out of computes both; through any other device (the
 * loopback, one without the capability) both are computed here.
 */
static void
ipv4_header_checksum(
	struct net_device *device,
	struct packet_buf *packet,
	struct ipv4_wire *header)
{
	uint16_t checksum;

	/* The device computes both. */
	if ((packet->flags & PACKET_BUF_TX_CSUM_TCP) != 0 &&
	    (device->capabilities & NET_DEVICE_CAP_TX_CSUM_IPV4_TCP) != 0) {
		packet->flags |= PACKET_BUF_TX_CSUM_IPV4;
		return;
	}

	/* A segment's left to a device that does not is computed with the header's. */
	if ((packet->flags & PACKET_BUF_TX_CSUM_TCP) != 0) {
		packet_buf_checksum_finish(packet);
		return;
	}

	/* The header's alone. */
	checksum = net_checksum(header, sizeof(*header));
	wire_put16(header->checksum, checksum);
}

/*
 * Sends a payload to an IPv4 destination that is not one of this host's
 * own, through a device, from its address and to a next hop the caller
 * found with a route lookup it keeps (TCP keeps them while
 * route_generation() does not move), without looking any of them up
 * again; no waiting for ARP.  The device's reference stays the caller's.
 */
int
ipv4_output_routed(
	struct net_device *device,
	uint32_t destination,
	uint32_t next_hop,
	uint8_t protocol,
	uint32_t source,
	struct packet_buf *packet)
{
	struct ipv4_wire *header;
	size_t payload;
	unsigned identifications;
	uint16_t identification;
	int error;

	/* Rejects a missing packet or device. */
	if (packet == NULL)
		return EINVAL;
	if (device == NULL) {
		packet_buf_free(packet);
		return ENETUNREACH;
	}

	/*
	 * Rejects a payload that cannot fit the MTU with a header.  A TSO
	 * packet, which only its device cuts, may go above the MTU up to what
	 * an IPv4 length holds (the device's own limit is checked as it is
	 * handed over).
	 */
	payload = packet_buf_total_length(packet);
	if ((packet->flags & PACKET_BUF_TX_TSO) != 0) {
		if (payload > IPV4_TOTAL_LENGTH_MAX - IPV4_HEADER_MIN) {
			packet_buf_free(packet);
			return EMSGSIZE;
		}
	} else if (packet->length > device->mtu - IPV4_HEADER_MIN) {
		packet_buf_free(packet);
		return EMSGSIZE;
	}

	/* Prepends the header. */
	header = packet_buf_push(packet, sizeof(*header));
	if (header == NULL) {
		packet_buf_free(packet);
		return ENOBUFS;
	}

	/*
	 * A TSO packet's segments take identifications after its own (the
	 * device counts them up), so all of them are taken at once.
	 */
	identifications = 1U;
	if ((packet->flags & PACKET_BUF_TX_TSO) != 0 && packet->gso_size != 0)
		identifications += (unsigned)((payload - 1U) / packet->gso_size);
	identification = ipv4_identification_take(0, identifications);

	/* Fills in the fixed fields of the header; this is TCP's path, so DF is set. */
	kern_memset(header, 0, sizeof(*header));
	header->version_ihl = 0x45U;
	header->tos = packet->traffic_class;
	wire_put16(header->total_length, (uint16_t)(payload + sizeof(*header)));
	wire_put16(header->identification, identification);
	wire_put16(header->fragment, IPV4_WIRE_DONT_FRAGMENT);
	header->ttl = 64;
	header->protocol = protocol;
	wire_put32(header->source, source);
	wire_put32(header->destination, destination);
	packet->l3_offset = (uint16_t)(packet->data - packet->storage);
	ipv4_header_checksum(device, packet, header);

	/* Sends the packet to the next hop, which ARP holds while it is resolved. */
	error = arp_output(device, next_hop, packet);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Sends a payload to an IPv4 destination, waiting for ARP resolution.
 */
int
ipv4_output_wait(
	struct net_device *device,
	uint32_t destination,
	uint8_t protocol,
	struct packet_buf *packet)
{
	int error;

	/* Reports why the send failed. */
	error = ipv4_output_common(device, destination, protocol, 0, 0, 1, packet);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Sends a broadcast with an explicit source address.
 *
 * Only the unspecified source to the limited broadcast is allowed, as a
 * DHCP client needs before it has an address.
 */
int
ipv4_output_source(
	struct net_device *device,
	uint32_t destination,
	uint8_t protocol,
	uint32_t source,
	struct packet_buf *packet)
{
	int error;

	/* Rejects anything but the unspecified source to the broadcast. */
	if (source != 0 || destination != INADDR_BROADCAST) {
		packet_buf_free(packet);
		return EINVAL;
	}

	/* Reports why the send failed. */
	error = ipv4_output_common(device, destination, protocol, source, 1, 0,
	    packet);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Sends a payload from one of this host's own addresses.
 *
 * An answer goes out from the address its question was sent to, which need
 * not be the address of the device that sends it: a question for another
 * interface's address arrives round the loopback device.
 */
int
ipv4_output_from(
	struct net_device *device,
	uint32_t destination,
	uint8_t protocol,
	uint32_t source,
	struct packet_buf *packet)
{
	int own;
	int error;

	/* Refuses a source this host does not own. */
	own = inet_address_is_local(source);
	if (!own) {
		packet_buf_free(packet);
		return EADDRNOTAVAIL;
	}

	/* Builds the header with the source and sends the packet. */
	error = ipv4_output_common(device, destination, protocol, source, 1, 0,
	    packet);
	if (error != 0)
		return error;

	/* Succeeded: the packet is on its way. */
	return 0;
}

/*
 * Initializes IPv4 and registers it with Ethernet.
 */
int
ipv4_init(
	void)
{
	int error;
	const char *line;

	/* Starts with an empty protocol table. */
	kern_memset(protocols, 0, sizeof(protocols));
	protocol_count = 0;
	atomic_store_release(&identification_whole, 0U);
	atomic_store_release(&identification_fragmentable, 0U);

	/* GRO only with its boot token. */
	ipv4_gro_on = 0;
	line = kern_boot_handoff("boot.command-line");
	if (line != NULL)
		ipv4_gro_on = kern_boot_parameters_token_present(line, IPV4_GRO_TOKEN) != 0;

	/* Announces that generic receive offload is on. */
	if (ipv4_gro_on != 0)
		kern_logf("ipv4: generic receive offload on\n");

	/* Receives IPv4 frames from Ethernet. */

	/* Reports why the registration failed. */
	error = ethernet_protocol_register(ETHERNET_TYPE_IPV4, ipv4_input);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Sends a payload as one IPv4 datagram, in fragments when it does not fit
 * the MTU and is not TCP's; the packet is always consumed.
 */
static int
ipv4_output_common(
	struct net_device *device,
	uint32_t destination,
	uint8_t protocol,
	uint32_t source,
	int source_given,
	int wait_for_neighbor,
	struct packet_buf *packet)
{
	struct net_route route;
	struct net_device *loopback;
	struct ipv4_send send;
	unsigned mtu;
	int have_route;
	int fragmented;
	int local;
	int error;

	/* Rejects a missing packet. */
	if (packet == NULL)
		return EINVAL;

	/* Rejects a payload that no IPv4 datagram's total length holds. */
	if (packet->length > IPV4_TOTAL_LENGTH_MAX - IPV4_HEADER_MIN) {
		packet_buf_free(packet);
		return EMSGSIZE;
	}

	/*
	 * Takes the route, and from it the device when none was given.  A
	 * given device uses only its own routes, so that a socket bound to it
	 * never sends to another device's gateway.
	 */
	loopback = NULL;
	have_route = 0;
	if (device != NULL)
		error = route_lookup_device_ref(destination, device, &route);
	else
		error = route_lookup_ref(destination, &route);
	if (error == 0)
		have_route = 1;
	if (device == NULL && have_route)
		device = route.device;
	if (device == NULL) {
		error = ENETUNREACH;
		goto fail;
	}

	/* Takes the device address as the source unless one was given. */
	if (!source_given) {
		error = inet_interface_address(device, &source, NULL, NULL);
		if (error != 0)
			goto fail;
	}

	/*
	 * A packet for one of this host's own addresses never leaves the host:
	 * it goes round the loopback device, which hands it straight back to
	 * input.  The source stays the one the outgoing device gave it, because
	 * the protocol above has already summed it into its checksum.
	 */
	local = inet_address_is_local(destination);
	if (local) {
		loopback = net_loopback_ref();
		if (loopback == NULL) {
			error = ENETUNREACH;
			goto fail;
		}

		/* Sends through the loopback device instead of the route's. */
		device = loopback;
	}

	/* A datagram too large for the device is cut up, but a TCP segment is refused. */
	mtu = device->mtu;
	fragmented = 0;
	if (packet->length > mtu - IPV4_HEADER_MIN) {
		if (protocol == IPPROTO_TCP) {
			error = EMSGSIZE;
			goto fail;
		}

		/* Sent in fragments below. */
		fragmented = 1;
	}

	/*
	 * Resolves the next hop, which is the gateway when the route has one.
	 * The limited broadcast stays on the link and never goes to a gateway.
	 */
	kern_memset(&send, 0, sizeof(send));
	send.device = device;
	send.source = source;
	send.destination = destination;
	send.protocol = protocol;
	if (destination == INADDR_BROADCAST)
		send.next_hop = destination;
	else if (have_route && route.gateway != 0)
		send.next_hop = route.gateway;
	else
		send.next_hop = destination;
	if (loopback != NULL) {
		/* The loopback device takes its own hardware address. */
		kern_memcpy(send.hardware, loopback->hwaddr, sizeof(send.hardware));
	} else if (wait_for_neighbor) {
		error = arp_resolve_wait(device, send.next_hop, send.hardware);
		if (error != 0)
			goto fail;
	} else {
		/* Without waiting, ARP resolves the next hop when the packet is sent. */
		send.through_arp = 1;
	}

	/* One identification for the datagram: every fragment of it carries the same one. */
	send.identification = ipv4_identification_take(protocol != IPPROTO_TCP, 1U);

	/* Sends it whole, TCP's with DF, or in fragments. */
	if (fragmented)
		error = ipv4_send_fragments(&send, mtu, packet);
	else if (protocol == IPPROTO_TCP)
		error = ipv4_send_one(&send, IPV4_WIRE_DONT_FRAGMENT, packet);
	else
		error = ipv4_send_one(&send, 0U, packet);
	if (have_route)
		route_release(&route);

	/* Drops the hold on the loopback device the packet went round. */
	if (loopback != NULL)
		net_device_release(loopback);

	/* Reports why the send failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;

fail:
	packet_buf_free(packet);
	if (have_route)
		route_release(&route);
	if (loopback != NULL)
		net_device_release(loopback);

	/* Reports why nothing was sent. */
	return error;
}

/*
 * Takes count identifications in a row for datagrams that may be fragmented,
 * or for those with DF; returns the first.
 */
static uint16_t
ipv4_identification_take(
	int fragmentable,
	unsigned count)
{
	atomic_uint_t *counter;
	unsigned taken;

	/* The count the datagram's kind goes by. */
	counter = &identification_whole;
	if (fragmentable)
		counter = &identification_fragmentable;

	/* The values after those taken before. */
	taken = atomic_fetch_add_relaxed(counter, count);

	/* Succeeded: the first of them. */
	return (uint16_t)(taken + 1U);
}

/*
 * Sends a datagram as fragments that fit mtu, each with its copy of its part
 * of the data, the offset in units of eight bytes and more fragments but on
 * the last.  The first one that fails stops the rest, as the datagram could
 * not be made whole without it.  The checksum of the protocol above covers
 * the whole datagram and was summed before.  The packet is consumed.
 */
static int
ipv4_send_fragments(
	const struct ipv4_send *send,
	unsigned mtu,
	struct packet_buf *packet)
{
	struct packet_buf *piece;
	size_t step;
	size_t offset;
	size_t length;
	uint16_t fragment;
	void *payload;
	int error;

	/* An MTU that holds no data cuts nothing. */
	if (mtu < IPV4_FRAGMENT_MTU_MIN) {
		packet_buf_free(packet);
		return EMSGSIZE;
	}

	/* The data each fragment carries: what fits the MTU, in whole units of eight bytes. */
	step = ((size_t)(mtu - IPV4_HEADER_MIN) / 8U) * 8U;

	/* One fragment for each step of the data, the last one shorter or not. */
	for (offset = 0; offset < packet->length; offset += length) {
		length = packet->length - offset;
		fragment = (uint16_t)((offset / 8U) & IPV4_WIRE_OFFSET_MASK);
		if (length > step) {
			length = step;
			fragment |= IPV4_WIRE_MORE_FRAGMENTS;
		}

		/* A packet of the fragment's own size. */
		piece = packet_buf_alloc_for(PACKET_BUF_DEFAULT_HEADROOM, length, 0U, &error);
		if (piece == NULL) {
			packet_buf_free(packet);
			return error;
		}

		/* Its part of the data. */
		payload = packet_buf_append(piece, length);
		if (payload == NULL) {
			packet_buf_free(piece);
			packet_buf_free(packet);
			return ENOBUFS;
		}
		kern_memcpy(payload, packet->data + offset, length);

		/* The datagram's Type of Service goes on every fragment. */
		piece->traffic_class = packet->traffic_class;
		error = ipv4_send_one(send, fragment, piece);
		if (error != 0) {
			packet_buf_free(packet);
			return error;
		}
	}

	/* The data is in the fragments. */
	packet_buf_free(packet);

	/* Succeeded: every fragment is on its way. */
	return 0;
}

/*
 * Puts the header in front of a datagram, or of one fragment of it, and
 * hands it to Ethernet, through ARP when the next hop was not resolved; the
 * packet is always consumed.
 */
static int
ipv4_send_one(
	const struct ipv4_send *send,
	uint16_t fragment,
	struct packet_buf *packet)
{
	struct ipv4_wire *header;
	uint16_t total;
	int error;

	/* Prepends the header. */
	header = packet_buf_push(packet, sizeof(*header));
	if (header == NULL) {
		packet_buf_free(packet);
		return ENOBUFS;
	}

	/* Fills in its fields and its checksum. */
	kern_memset(header, 0, sizeof(*header));
	header->version_ihl = 0x45U;
	header->tos = packet->traffic_class;
	total = (uint16_t)packet->length;
	wire_put16(header->total_length, total);
	wire_put16(header->identification, send->identification);
	wire_put16(header->fragment, fragment);
	header->ttl = 64;
	header->protocol = send->protocol;
	wire_put32(header->source, send->source);
	wire_put32(header->destination, send->destination);
	packet->l3_offset = (uint16_t)(packet->data - packet->storage);
	ipv4_header_checksum(send->device, packet, header);

	/* Sends the packet as an Ethernet frame; without waiting, ARP holds it while the next hop is resolved. */
	if (send->through_arp)
		error = arp_output(send->device, send->next_hop, packet);
	else
		error = ethernet_output(send->device, send->hardware, ETHERNET_TYPE_IPV4, packet);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Receives an IPv4 packet from Ethernet; the packet is always consumed. */
static int
ipv4_input(
	struct packet_buf *packet)
{
	const struct ipv4_wire *header;
	uint32_t source;
	uint32_t destination;
	int accepted;
	uint16_t total;
	uint16_t fragment;
	size_t header_length;
	size_t merged_total;
	unsigned index;
	int fragmented;
	int error;

	/* Drops a packet without a device or a complete header. */
	if (packet == NULL ||
	    packet->device == NULL ||
	    packet->length < sizeof(*header)) {
		packet_buf_free(packet);
		return EINVAL;
	}

	/* Drops a malformed or corrupt packet. */
	header = (const struct ipv4_wire *)packet->data;
	header_length = (size_t)(header->version_ihl & 0x0fU) * 4U;
	total = wire_get16(header->total_length);
	fragment = wire_get16(header->fragment);
	if ((header->version_ihl >> 4) != 4U ||
	    header_length < IPV4_HEADER_MIN ||
	    header_length > packet->length ||
	    total < header_length ||
	    total > packet->length ||
	    ((packet->flags & PACKET_BUF_RX_CSUM_IPV4) == 0 && net_checksum(header, header_length) != 0)) {
		packet_buf_free(packet);
		return EINVAL;
	}

	/* Records the addresses and the network layer position. */
	source = wire_get32(header->source);
	destination = wire_get32(header->destination);
	if (packet->l3_offset == PACKET_OFFSET_NONE)
		packet->l3_offset = (uint16_t)(packet->data - packet->storage);
	packet->l3_length = total;

	/* Keeps only broadcasts on a broadcast-capable running device ... */
	if (destination == INADDR_BROADCAST) {
		if ((net_device_flags_get(packet->device) &
		     (NET_DEVICE_UP | NET_DEVICE_RUNNING |
		    NET_DEVICE_BROADCAST)) != (NET_DEVICE_UP | NET_DEVICE_RUNNING |
		    NET_DEVICE_BROADCAST)) {
			packet_buf_free(packet);
			return 0;
		}
	} else {
		/* ... and packets for the device's own or subnet address. */
		accepted = ipv4_accepts_destination(packet->device, destination);
		if (!accepted) {
			packet_buf_free(packet);
			return 0;
		}
	}

	/*
	 * A fragment waits for the rest of its datagram; once whole, the
	 * datagram goes on in a packet of its own as one that came whole.
	 */
	fragmented = 0;
	if ((fragment & (IPV4_WIRE_MORE_FRAGMENTS | IPV4_WIRE_OFFSET_MASK)) != 0U) {
		fragmented = 1;

		/* The fragment is consumed: kept or dropped. */
		error = ipv4_fragment_input(&packet);
		if (error != 0)
			return 0;

		/* The header and lengths of the whole datagram. */
		header = (const struct ipv4_wire *)packet->data;
		header_length = (size_t)(header->version_ihl & 0x0fU) * 4U;
		total = wire_get16(header->total_length);
	}

	/*
	 * With the boot token, merges onto a TCP segment the ones of its flow
	 * that follow it in the input queue.  The IP length the protocol sees
	 * counts them; the head itself keeps its own datagram's length.  A
	 * reassembled datagram merges nothing.
	 */
	merged_total = total;
	if (ipv4_gro_on != 0 && !fragmented) {
		if (header->protocol == IPPROTO_TCP)
			merged_total = ipv4_gro(packet, total);
	}

	/* Records the length of the datagram the merge made. */
	packet->l3_length = (uint16_t)merged_total;

	/* Trims the frame padding off the head's own datagram and strips the header. */
	if (packet_buf_trim(packet, total) != 0 ||
	    packet_buf_pull(packet, header_length) == NULL) {
		packet_buf_free(packet);
		return EINVAL;
	}

	packet->l4_offset = (uint16_t)(packet->data - packet->storage);

	/* Records the ECN field for the protocol (TCP's congestion feedback). */
	packet->ecn = (uint8_t)(header->tos & PACKET_BUF_ECN_MASK);

	/* Hands the payload to its protocol. */
	for (index = 0; index < protocol_count; index++) {
		if (protocols[index].protocol == header->protocol) {
			error = protocols[index].input(packet, source, destination);
			return error;
		}
	}

	/* Drops a packet of an unregistered protocol. */
	packet_buf_free(packet);

	/* Reports the dropped packet. */
	return 0;
}

/*
 * Tells whether a device keeps a packet sent to a unicast destination.
 *
 * A device keeps packets for its own address and its subnet broadcast.  The
 * loopback device also keeps packets for the addresses of the other
 * interfaces, because output sends those round it instead of onto a wire.
 */
static int
ipv4_accepts_destination(
	struct net_device *device,
	uint32_t destination)
{
	uint32_t local;
	uint32_t broadcast;
	unsigned flags;
	int error;
	int own;

	/* Keeps a packet for the device's own address or its broadcast. */
	error = inet_interface_address(device, &local, NULL, &broadcast);
	if (error == 0) {
		if (destination == local)
			return 1;
		if (destination == broadcast)
			return 1;
	}

	/* Any other device keeps nothing else. */
	flags = net_device_flags_get(device);
	if ((flags & NET_DEVICE_LOOPBACK) == 0)
		return 0;

	/* The loopback device keeps what is addressed to this host. */
	own = inet_address_is_local(destination);
	if (!own)
		return 0;

	/* Succeeded: the packet is for this host. */
	return 1;
}

/*
 * Merges onto a received TCP segment the segments of its flow that follow
 * it in the input queue, and reports the IP length of the whole.
 *
 * packet is at its IPv4 header, which input found valid, for this host,
 * and total bytes long.  A segment the head's rules refuse is left alone
 * (total).  Each merged segment has its IPv4 and TCP checksums checked, or
 * checked by the device, and is left at its payload with its own headers
 * in front of it, so that TCP can put it back as it came.  With at least
 * one merged, the head's IP header carries the whole length (and a
 * checksum for it), both checksums count as checked, and gro_segs says
 * how many segments the packet stands for.
 */
static size_t
ipv4_gro(
	struct packet_buf *packet,
	size_t total)
{
	struct ipv4_gro_flow flow;
	struct ipv4_wire *ip;
	const struct ipv4_wire *merged_ip;
	const struct tcp_wire *merged_tcp;
	struct packet_buf *tail;
	struct packet_buf *merged;
	unsigned segments;
	size_t payload;
	uint16_t checksum;
	uint8_t merged_flags;
	int eligible;
	void *pulled;

	/* A segment that may not head a merge is left as it came. */
	eligible = ipv4_gro_head(packet, total, &flow);
	if (!eligible)
		return total;

	/* Takes the following segments of the flow, in order, up to the limits or a PSH. */
	tail = packet;
	segments = 1;
	while (segments < IPV4_GRO_SEGMENTS_MAX) {
		merged = ethernet_input_take_following(packet, ipv4_gro_follows, &flow);
		if (merged == NULL)
			break;

		/* Its own TCP checksum, unless the device found it right; a corrupt one is dropped as TCP would. */
		merged_ip = (const struct ipv4_wire *)merged->data;
		checksum = 0;
		if ((merged->flags & PACKET_BUF_RX_CSUM_L4) == 0) {
			checksum = net_checksum_pseudo(wire_get32(merged_ip->source),
						       wire_get32(merged_ip->destination),
						       IPPROTO_TCP,
						       merged->data + IPV4_HEADER_MIN,
						       merged->length - IPV4_HEADER_MIN);
		}

		/* A merged datagram whose checksum fails is dropped. */
		if (checksum != 0) {
			packet_buf_free(merged);
			break;
		}

		/* What IP input would record on it, its headers kept in front of its payload. */
		merged_tcp = (const struct tcp_wire *)(merged->data + IPV4_HEADER_MIN);
		merged_flags = merged_tcp->flags;
		merged->l3_length = (uint16_t)merged->length;
		merged->ecn = (uint8_t)(merged_ip->tos & PACKET_BUF_ECN_MASK);
		merged->flags |= PACKET_BUF_RX_CSUM_IPV4 | PACKET_BUF_RX_CSUM_L4;
		payload = merged->length - IPV4_HEADER_MIN - flow.tcp_header_length;
		pulled = packet_buf_pull(merged, IPV4_HEADER_MIN);
		if (pulled == NULL) {
			packet_buf_free(merged);
			break;
		}

		/* Records where the TCP header starts. */
		merged->l4_offset = (uint16_t)(merged->data - merged->storage);
		pulled = packet_buf_pull(merged, flow.tcp_header_length);
		if (pulled == NULL) {
			packet_buf_free(merged);
			break;
		}

		/* Hangs it after the last one; the next must start where its payload ends. */
		tail->gro_next = merged;
		tail = merged;
		segments++;
		flow.next_sequence += (uint32_t)payload;
		flow.total += payload;

		/* A PSH ends the packet. */
		if ((merged_flags & IPV4_GRO_TCP_PSH) != 0)
			break;
	}

	/* Nothing followed. */
	if (segments == 1)
		return total;

	/* The head now stands for the whole, as one valid datagram. */
	ip = (struct ipv4_wire *)packet->data;
	wire_put16(ip->total_length, (uint16_t)flow.total);
	wire_put16(ip->checksum, 0);
	checksum = net_checksum(ip, IPV4_HEADER_MIN);
	wire_put16(ip->checksum, checksum);
	packet->flags |= PACKET_BUF_RX_CSUM_IPV4 | PACKET_BUF_RX_CSUM_L4;
	packet->gro_segs = (uint16_t)segments;

	/* Succeeded: the IP length of the merged packet. */
	return flow.total;
}

/*
 * Tests whether a received TCP segment may head a merge, and records its
 * flow.  It may when it is not shared, did not come round the loopback, has
 * no IPv4 options and no frame padding, carries payload, its flags are ACK
 * with at most ECE and CWR, its options at most timestamps, and its TCP
 * checksum holds (checked here unless the device did, and marked so that
 * TCP does not check it again).
 */
static int
ipv4_gro_head(
	struct packet_buf *packet,
	size_t total,
	struct ipv4_gro_flow *flow)
{
	const struct ipv4_wire *ip;
	const struct tcp_wire *tcp;
	size_t header_length;
	unsigned references;
	unsigned device_flags;
	uint16_t checksum;
	uint8_t flags;
	int options;

	/* A shared packet, or one the loopback turned round, is not this host's to rewrite. */
	references = refcount_load(&packet->refcount);
	if (references != 1U)
		return 0;

	/* Reads the device flags to refuse a loopback packet. */
	device_flags = net_device_flags_get(packet->device);
	if ((device_flags & NET_DEVICE_LOOPBACK) != 0)
		return 0;

	/* No IPv4 options, and the frame exactly the datagram. */
	ip = (const struct ipv4_wire *)packet->data;
	if (ip->version_ihl != 0x45U || packet->length != total)
		return 0;

	/* A whole TCP header with payload after it. */
	if (total < IPV4_HEADER_MIN + IPV4_GRO_TCP_HEADER_MIN)
		return 0;

	/* Reads the TCP header that follows the IPv4 header. */
	tcp = (const struct tcp_wire *)(packet->data + IPV4_HEADER_MIN);
	header_length = (size_t)(tcp->data_offset >> 4) * 4U;
	if (header_length < IPV4_GRO_TCP_HEADER_MIN ||
	    IPV4_HEADER_MIN + header_length >= total)
		return 0;

	/* ACK, with at most ECE and CWR besides: no SYN, FIN, RST, URG or PSH. */
	flags = (uint8_t)(tcp->flags & ~(IPV4_GRO_TCP_ECE | IPV4_GRO_TCP_CWR));
	if (flags != IPV4_GRO_TCP_ACK)
		return 0;

	/* Options at most timestamps. */
	options = ipv4_gro_options(tcp, header_length);
	if (!options)
		return 0;

	/* The TCP checksum holds, found by the device or here. */
	if ((packet->flags & PACKET_BUF_RX_CSUM_L4) == 0) {
		checksum = net_checksum_pseudo(wire_get32(ip->source),
					       wire_get32(ip->destination),
					       IPPROTO_TCP,
					       tcp,
					       total - IPV4_HEADER_MIN);
		if (checksum != 0)
			return 0;

		/* Checked once: TCP takes it as the device's. */
		packet->flags |= PACKET_BUF_RX_CSUM_L4;
	}

	/* Succeeded: the flow a following segment must match. */
	flow->ip = ip;
	flow->tcp = tcp;
	flow->tcp_header_length = header_length;
	flow->next_sequence = wire_get32(tcp->sequence) + (uint32_t)(total - IPV4_HEADER_MIN - header_length);
	flow->total = total;
	return 1;
}

/*
 * Tests whether a TCP header's options are ones GRO merges: none, or NOP,
 * NOP and timestamps.  Any other (SACK blocks, the Accurate ECN option,
 * one this end does not know) belongs to TCP segment by segment.
 */
static int
ipv4_gro_options(
	const struct tcp_wire *tcp,
	size_t header_length)
{
	const uint8_t *option;

	/* No options. */
	if (header_length == IPV4_GRO_TCP_HEADER_MIN)
		return 1;

	/* Only the timestamps' length is left. */
	if (header_length != IPV4_GRO_TCP_HEADER_TIMESTAMPS)
		return 0;

	/* NOP, NOP, then timestamps of 10 bytes. */
	option = (const uint8_t *)tcp + IPV4_GRO_TCP_HEADER_MIN;
	if (option[0] != 1U || option[1] != 1U || option[2] != 8U || option[3] != 10U)
		return 0;

	/* Succeeded: timestamps alone. */
	return 1;
}

/*
 * Tests whether a queued frame's network-layer bytes follow the flow GRO
 * is merging: an IPv4 datagram whose header is the head's but for its
 * length, identification and checksum (so the same ECN field, fragment
 * field, TTL and addresses) and whose length is the frame's, with a valid
 * header checksum; a TCP segment of the same ports, starting at the next
 * sequence number, with payload, the same acknowledgement, data offset
 * byte (header length and AE), window and option bytes, and the head's
 * flags or those and PSH; and room for it in the IP length.  It runs under
 * the input queue's lock and reads headers only; the TCP checksum is the
 * caller's to check.
 */
static int
ipv4_gro_follows(
	const uint8_t *network,
	size_t length,
	uint32_t packet_flags,
	void *context)
{
	const struct ipv4_gro_flow *flow;
	const struct ipv4_wire *ip;
	const struct tcp_wire *tcp;
	size_t total;
	size_t payload;
	uint32_t sequence;
	uint16_t checksum;
	uint8_t flags;
	int differs;

	/* The flow being merged. */
	flow = context;

	/* Too short for the head's headers and a byte of payload. */
	if (length <= IPV4_HEADER_MIN + flow->tcp_header_length)
		return 0;

	/* The IPv4 header: the head's but for length, identification and checksum. */
	ip = (const struct ipv4_wire *)network;
	if (ip->version_ihl != flow->ip->version_ihl ||
	    ip->tos != flow->ip->tos ||
	    ip->ttl != flow->ip->ttl ||
	    ip->protocol != flow->ip->protocol)
		return 0;
	differs = kern_memcmp(ip->fragment, flow->ip->fragment, sizeof(ip->fragment));
	if (differs != 0)
		return 0;

	/* Compares the source and destination addresses. */
	differs = kern_memcmp(ip->source, flow->ip->source, sizeof(ip->source) + sizeof(ip->destination));
	if (differs != 0)
		return 0;

	/* Exactly the frame, and room for it in the merged datagram. */
	total = wire_get16(ip->total_length);
	if (total != length)
		return 0;

	/* Takes the payload length and refuses a merge that would exceed the IPv4 length limit. */
	payload = total - IPV4_HEADER_MIN - flow->tcp_header_length;
	if (flow->total + payload > IPV4_TOTAL_LENGTH_MAX)
		return 0;

	/* A header checksum that holds, found by the device or here. */
	if ((packet_flags & PACKET_BUF_RX_CSUM_IPV4) == 0) {
		checksum = net_checksum(ip, IPV4_HEADER_MIN);
		if (checksum != 0)
			return 0;
	}

	/* The same ports, at the next sequence number. */
	tcp = (const struct tcp_wire *)(network + IPV4_HEADER_MIN);
	differs = kern_memcmp(tcp->source, flow->tcp->source, sizeof(tcp->source) + sizeof(tcp->destination));
	if (differs != 0)
		return 0;

	/* Reads the sequence number of the segment. */
	sequence = wire_get32(tcp->sequence);
	if (sequence != flow->next_sequence)
		return 0;

	/* The same acknowledgement, data offset byte and window. */
	differs = kern_memcmp(tcp->acknowledgement, flow->tcp->acknowledgement, sizeof(tcp->acknowledgement));
	if (differs != 0)
		return 0;

	/* Compares the data offset byte. */
	if (tcp->data_offset != flow->tcp->data_offset)
		return 0;

	/* Compares the window. */
	differs = kern_memcmp(tcp->window, flow->tcp->window, sizeof(tcp->window));
	if (differs != 0)
		return 0;

	/* The head's flags, a PSH allowed besides. */
	flags = (uint8_t)(tcp->flags & ~IPV4_GRO_TCP_PSH);
	if (flags != flow->tcp->flags)
		return 0;

	/* The same option bytes: the same timestamps, or none. */
	differs = kern_memcmp((const uint8_t *)tcp + IPV4_GRO_TCP_HEADER_MIN,
			      (const uint8_t *)flow->tcp + IPV4_GRO_TCP_HEADER_MIN,
			      flow->tcp_header_length - IPV4_GRO_TCP_HEADER_MIN);
	if (differs != 0)
		return 0;

	/* Succeeded: it follows. */
	return 1;
}
