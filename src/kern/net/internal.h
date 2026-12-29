/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declarations private to the network implementation.
 *
 * These interfaces connect the protocol files to each other and are not part
 * of the kernel's public network API.  A protocol registers its input
 * handler, hands finished datagrams to the layer below, and wakes the shared
 * network worker through this header.
 */

#ifndef KERN_KERN_NET_INTERNAL_H
#define KERN_KERN_NET_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

struct net_device;
struct packet_buf;
struct socket;

void net_worker_wakeup(void);

/*
 * GRO's look ahead into the input queue (core.c): the oldest queued frame,
 * taken off the queue only when follows says it follows the packet being
 * received.  follows runs under the input queue's spinlock with
 * interrupts off, so it only reads the frame's headers.
 */
typedef int (*net_input_follows_fn)(const struct packet_buf *candidate, void *context);

struct packet_buf *
net_input_take_following(
	net_input_follows_fn follows,
	void *context);

/*
 * The same at the link layer (ethernet.c): the next frame when it came
 * from head's device to this host with head's Ethernet header and follows
 * accepts its network-layer bytes, offered to the packet sockets and
 * stripped of its Ethernet header as ethernet_input does.
 */
typedef int (*ethernet_follows_fn)(const uint8_t *network, size_t length, uint32_t packet_flags, void *context);

struct packet_buf *
ethernet_input_take_following(
	const struct packet_buf *head,
	ethernet_follows_fn follows,
	void *context);

struct net_device *
net_loopback_ref(void);

int
inet_address_is_local(
	uint32_t address);

int
inet_address_ifindex(
	uint32_t address,
	unsigned *ifindex);

typedef int (*ipv4_input_fn)(struct packet_buf *, uint32_t source, uint32_t destination);

uint16_t
net_checksum(
	const void *,
	size_t);

uint16_t
net_checksum_pseudo(
	uint32_t source,
	uint32_t destination,
	uint8_t protocol,
	const void *,
	size_t);

uint16_t
net_checksum_pseudo_partial(
	uint32_t source,
	uint32_t destination,
	uint8_t protocol,
	size_t length);

uint16_t
net_checksum_pseudo6(
	const uint8_t source[16],
	const uint8_t destination[16],
	uint8_t next_header,
	const void *,
	size_t);

int
arp_init(void);

int
arp_resolve(
	struct net_device *,
	uint32_t address,
	uint8_t hardware[6]);

int
arp_resolve_wait(
	struct net_device *,
	uint32_t address,
	uint8_t hardware[6]);

int
arp_request(
	struct net_device *,
	uint32_t address);

void
arp_purge_device(
	struct net_device *);

int
arp_output(
	struct net_device *,
	uint32_t address,
	struct packet_buf *);

int
ipv4_init(void);

int
ipv4_protocol_register(
	uint8_t protocol,
	ipv4_input_fn input);

int
ipv4_output(
	struct net_device *,
	uint32_t destination,
	uint8_t protocol,
	struct packet_buf *);

int
ipv4_output_routed(
	struct net_device *,
	uint32_t destination,
	uint32_t next_hop,
	uint8_t protocol,
	uint32_t source,
	struct packet_buf *);

int
ipv4_output_sourced(
	struct net_device *,
	uint32_t destination,
	uint8_t protocol,
	uint32_t source,
	struct packet_buf *);

int
ipv4_output_wait(
	struct net_device *,
	uint32_t destination,
	uint8_t protocol,
	struct packet_buf *);

int
ipv4_output_source(
	struct net_device *,
	uint32_t destination,
	uint8_t protocol,
	uint32_t source,
	struct packet_buf *);

int
ipv4_output_from(
	struct net_device *,
	uint32_t destination,
	uint8_t protocol,
	uint32_t source,
	struct packet_buf *);

/*
 * Takes a fragment (ipv4-frag.c): 0 with *packet the whole datagram, else
 * the fragment was consumed.
 */
int
ipv4_fragment_input(
	struct packet_buf **packet);

/* Destination unreachable and its codes used across ICMP and UDP (RFC 792). */
#define ICMP_UNREACHABLE		3U
#define ICMP_UNREACHABLE_PROTOCOL	2U
#define ICMP_UNREACHABLE_PORT		3U

int
icmp_init(void);

/*
 * Sends an ICMP error about a packet whose IPv4 header is at its l3_offset,
 * where the rules allow one; the packet is consumed.
 */
void
icmp_error(
	struct packet_buf *packet,
	uint8_t type,
	uint8_t code);

/*
 * Gives the MTU of the IPv4 path to a destination: link_mtu, or less while
 * a fragmentation needed that TCP took for it is remembered.
 */
unsigned
icmp_path_mtu(
	uint32_t destination,
	unsigned link_mtu);

int
icmp_socket_create(
	int protocol,
	struct socket **result);

int
icmp6_socket_create(
	int protocol,
	struct socket **result);

int
udp_init(void);

int
udp_socket_create(
	int protocol,
	struct socket **result);

/*
 * Delivers an ICMP unreachable error (ECONNREFUSED or ENOPROTOOPT) to the
 * connected IPv4 or IPv4-mapped IPv6 UDP socket matching the 4-tuple.
 */
void
udp4_error(
	uint32_t source,
	uint32_t destination,
	uint16_t source_port,
	uint16_t destination_port,
	int error);

int
tcp_init(void);

int
tcp_socket_create(
	int protocol,
	struct socket **result);

void
tcp_timer_run(void);

/*
 * Asks the network worker for another pass of tcp_timer_run() before it
 * sleeps: an acknowledgement made an immediate resend or output due.
 * Safe from any context; the flag is cleared when the pass starts.
 */
void
tcp_timer_pass_request(void);

/* Tells whether a pass was asked for since the last one started. */
int
tcp_timer_pass_wanted(void);

/*
 * Sends the acknowledgements TCP delayed for the end of a batch of input
 * (each connection that took a single segment since it last sent): the
 * network worker calls it when it has taken every packet that had arrived.
 */
void
tcp_ack_flush(void);

uint64_t
tcp_timer_next_deadline(void);

/*
 * Tells whether a fragmentation needed quoting a TCP segment this host
 * sent (its IPv4 source and destination, ports and sequence number)
 * answers one of a connection's unacknowledged segments (RFC 5927 section
 * 4.1), and so may lower the path's MTU.
 */
int
tcp4_path_mtu_quotes_segment(
	uint32_t source,
	uint32_t destination,
	uint16_t source_port,
	uint16_t destination_port,
	uint32_t sequence);

/* Cuts the segments of the connections to an IPv4 destination to its new path MTU. */
void
tcp4_path_mtu_lowered(
	uint32_t destination,
	unsigned mtu);

#endif
