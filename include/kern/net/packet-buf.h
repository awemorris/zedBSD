/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Packet buffer
 */

#ifndef KERN_KERN_NET_PACKET_BUF_H
#define KERN_KERN_NET_PACKET_BUF_H

#include <kern/atomic.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The packets of the whole stack, in two classes of one pool: standard
 * packets of PACKET_BUF_STORAGE_SIZE, and on the 64-bit machines a few
 * jumbo packets large enough for the largest IPv4 datagram (65535 bytes,
 * put together from fragments or sent in them) with its headroom; a frame,
 * a 9000-byte one too, takes no more than PACKET_BUF_FRAME_STORAGE_SIZE.  A
 * 64-bit machine's TCP offers a window of 128 KB to start with, a packet
 * for each kilobyte of it, which grows by itself to a megabyte while the
 * receive queues together take no more than a quarter of the pool, and
 * keeps a copy of each segment it sends until the peer has it (768 of them
 * a connection to start with, growing to 4096 with the window as long as
 * the pool has free packets for them): 16384 packets, about 38 MB, let one
 * connection keep 4096 segments in flight (a 6 MB window, a 10 Gbit/s path
 * of 5 ms) and leave as many again to a second sender, the receive queues
 * and the frames that arrive.  The 32-bit boards keep the small pool their
 * memory map was laid out for and have no jumbo packets.
 *
 * PACKET_BUF_JUMBO_RESERVE jumbo packets are kept for the drivers'
 * receive (PACKET_BUF_ALLOC_RECEIVE): a sender or a copy that would take
 * one of the last of them is refused, so the frames that arrive still
 * find a packet while sockets hold the others.
 *
 * In the same way PACKET_BUF_HOLD_RESERVE standard packets are kept from
 * a caller that holds its packet for as long as a peer takes to answer
 * (PACKET_BUF_ALLOC_HOLD: TCP's copies for retransmission): the senders to
 * slow peers together take no more than the rest, and the frames that
 * arrive, the receive queues and the packets that only pass through
 * (acknowledgements, datagrams, resends) still find one.
 * CONFIG_PACKET_BUF_POOL_COUNT (an unsigned literal) sets another count of
 * standard packets on the 64-bit machines, for a build that holds two
 * hosts' packets in one pool.
 */
#if defined(HAL_ARCH_X86_64) || defined(HAL_ARCH_ARM64) || \
    defined(HAL_ARCH_RISCV64)
#if defined(CONFIG_PACKET_BUF_POOL_COUNT)
#define PACKET_BUF_POOL_COUNT		CONFIG_PACKET_BUF_POOL_COUNT
#else
#define PACKET_BUF_POOL_COUNT		16384U
#endif
#ifndef KERN_HEADER_DRIVER_ONLY
/* Pool sizing; kernel only.  The most one frame and its headroom take, and a jumbo packet's storage. */
#define PACKET_BUF_FRAME_STORAGE_SIZE	9216U
#define PACKET_BUF_JUMBO_STORAGE_SIZE	65664U
#endif
#define PACKET_BUF_JUMBO_COUNT		32U
#ifndef KERN_HEADER_DRIVER_ONLY
/* Pool reserves; kernel only. */
#define PACKET_BUF_JUMBO_RESERVE	8U
#define PACKET_BUF_HOLD_RESERVE		256U
#endif
#else
#define PACKET_BUF_POOL_COUNT		32U
#ifndef KERN_HEADER_DRIVER_ONLY
/* Pool sizing; kernel only.  The most one frame and its headroom take, and a jumbo packet's storage. */
#define PACKET_BUF_FRAME_STORAGE_SIZE	2048U
#define PACKET_BUF_JUMBO_STORAGE_SIZE	2048U
#endif
#define PACKET_BUF_JUMBO_COUNT		0U
#ifndef KERN_HEADER_DRIVER_ONLY
/* Pool reserves; kernel only. */
#define PACKET_BUF_JUMBO_RESERVE	0U
#define PACKET_BUF_HOLD_RESERVE		8U
#endif
#endif
#ifndef KERN_HEADER_DRIVER_ONLY
/* Storage sizes; kernel only. */
#define PACKET_BUF_STORAGE_SIZE	2048U

/* The largest storage any packet has: a datagram with its headroom; one frame takes PACKET_BUF_FRAME_STORAGE_SIZE at most. */
#define PACKET_BUF_MAX_STORAGE_SIZE	PACKET_BUF_JUMBO_STORAGE_SIZE
#endif

/* packet_buf_alloc_for: the caller is a driver's receive, which may take the reserved jumbo packets. */
#define PACKET_BUF_ALLOC_RECEIVE	0x1U
#ifndef KERN_HEADER_DRIVER_ONLY
/* For senders that hold packets; kernel only. */
/* packet_buf_alloc_for: the caller holds the packet until a peer answers, and leaves the reserved standard packets. */
#define PACKET_BUF_ALLOC_HOLD		0x2U
#endif
#define PACKET_BUF_DEFAULT_HEADROOM	64U
#define PACKET_OFFSET_NONE	UINT16_MAX

/*
 * The checksums a device computes or checked, in a packet's flags.
 *
 * On the way out the protocol sets them only for a device whose
 * capabilities say it computes them (NET_DEVICE_CAP_TX_CSUM_IPV4_TCP):
 * PACKET_BUF_TX_CSUM_TCP, the device completes the TCP checksum, whose
 * field holds the folded sum of the pseudo-header, not complemented
 * (net_checksum_pseudo_partial); PACKET_BUF_TX_CSUM_IPV4, the device fills
 * the IPv4 header's checksum, whose field is zero.  l3_offset and
 * l4_offset name the headers.  The device's own copy of the frame is what
 * the checksum goes into; the packet keeps the partial one.
 *
 * On the way in the driver sets them for what the device checked and found
 * right: PACKET_BUF_RX_CSUM_IPV4, the IPv4 header's checksum;
 * PACKET_BUF_RX_CSUM_L4, the TCP or UDP checksum with its pseudo-header,
 * over IPv4 or IPv6.  A checksum the device found wrong, or did not check,
 * is not marked, and the stack checks it itself.
 */
#define PACKET_BUF_TX_CSUM_TCP		0x00000001U
#define PACKET_BUF_TX_CSUM_IPV4		0x00000002U
#define PACKET_BUF_RX_CSUM_IPV4		0x00000004U
#define PACKET_BUF_RX_CSUM_L4		0x00000008U

/*
 * A TSO packet (in a packet's flags), given only to a device whose
 * capabilities take one (net-device.h, NET_DEVICE_CAP_TSO4 and
 * NET_DEVICE_CAP_TSO6).  Its own bytes (data, length) are the headers; the
 * payload is its fragments (frags, frag_count), each a reference on a
 * packet that lends length bytes of its storage from offset, which nothing
 * writes while lent.  The device cuts the payload into segments of
 * gso_size bytes, the last one shorter or not.  packet_buf_free releases
 * the fragments' references with the packet; packet_buf_copy,
 * packet_buf_copy_region and packet_buf_checksum_finish refuse one (NULL,
 * or the packet left as it is); packet_buf_physical names the headers
 * only; packet_buf_total_length counts the fragments too.  frags lies in
 * the packet's own storage, after the headers, at most
 * PACKET_BUF_FRAGS_MAX of them.
 */
#define PACKET_BUF_TX_TSO		0x00000010U
#define PACKET_BUF_FRAGS_MAX		64U

#ifndef KERN_HEADER_DRIVER_ONLY
/* Retry marking; kernel only. */
/*
 * A packet whose sender sends it again when the device refuses it (in a
 * packet's flags): the sender keeps what a refusal (ENOBUFS, EBUSY) gave
 * back and hands it to the device again later, so a refusal costs it only
 * time.  A device whose transmit queue has no queue in front of it may
 * refuse such a packet a little before the queue is full, keeping the
 * last places for the packets of senders that do not send again (an echo
 * reply, a datagram, a neighbour's answer), which a refusal loses.
 */
#define PACKET_BUF_TX_RETRIED		0x00000020U
#endif

#ifndef KERN_HEADER_DRIVER_ONLY
/* ECN field values; kernel only. */
/*
 * The values of a received packet's ECN field: not ECN-capable, ECT(1),
 * ECT(0), and Congestion Experienced.
 *
 * Values referenced: RFC 3168 section 5 (the ECN field's codepoints).
 */
#define PACKET_BUF_ECN_NOT_ECT	0x0U
#define PACKET_BUF_ECN_ECT1	0x1U
#define PACKET_BUF_ECN_ECT0	0x2U
#define PACKET_BUF_ECN_CE	0x3U
#define PACKET_BUF_ECN_MASK	0x3U
#endif

struct net_device;

#ifndef KERN_HEADER_DRIVER_ONLY
/* Pool statistics; kernel only. */
/*
 * The packet pool's use at one moment (packet_buf_pool_usage): for the
 * standard packets and then the jumbo ones, the class's size, the packets
 * taken now and the most ever taken, and how many allocations found none
 * free to them (outside the reserve the caller may not take), and the jumbo
 * packets kept for the drivers' receive.
 */
struct packet_buf_pool_usage {
	unsigned total;
	unsigned used;
	unsigned used_max;
	uint64_t alloc_failures;
	unsigned jumbo_total;
	unsigned jumbo_used;
	unsigned jumbo_used_max;
	unsigned jumbo_reserve;
	uint64_t jumbo_alloc_failures;
};
#endif

/* One fragment of a TSO packet: the packet that lends the bytes (a reference), and where in its storage they lie. */
struct packet_buf_frag {
	struct packet_buf *packet;
	uint16_t offset;
	uint16_t length;
};

struct packet_buf {
	uint8_t *storage;
	uint8_t *data;
	size_t capacity;
	size_t length;
	uint16_t l2_offset;
	uint16_t l3_offset;
	uint16_t l4_offset;
	uint16_t l3_length;
	uint16_t protocol;
	uint32_t flags;
	struct net_device *device;
	struct packet_buf *next;
	refcount_t refcount;
	/*
	 * Large enough for sockaddr_storage.  Network drivers may use only the

	 * * leading bytes; AF_UNIX datagrams retain their complete source name.
	 */
	uint8_t source_address[128];
	uint8_t source_length;
	/*
	 * The hop limit an IPv6 datagram came with, kept on the copy queued
	 * for a socket that asked for it (IPV6_RECVHOPLIMIT, ws177-p044);
	 * hop_limit_known says it was kept.
	 */
	uint8_t hop_limit;
	uint8_t hop_limit_known;
	/*
	 * The Type of Service byte (IPv4) or traffic class (IPv6) the IP
	 * header of an outgoing packet is given: what the sending socket's
	 * IP_TOS or IPV6_TCLASS asks for, 0 for every other packet.
	 */
	uint8_t traffic_class;
	/*
	 * The ECN field (PACKET_BUF_ECN_*) the IP header of a received packet
	 * came with.  IPv4 and IPv6 input record it on every packet they
	 * hand to a protocol, an IPv6 datagram's after reassembly has
	 * combined its fragments' fields (RFC 3168 section 5.3); a packet
	 * that did not come through IP input has 0, not ECN-capable.
	 */
	uint8_t ecn;
	/*
	 * What a datagram queued for a socket came with, kept on the packet
	 * queued for a socket that asked for it: the Type of Service byte or
	 * traffic class (receive_class_version says of which IP version, 4 or
	 * 6; 0 when not kept), and the realtime clock when it was queued
	 * (receive_time_known says it was kept).
	 */
	uint8_t receive_class;
	uint8_t receive_class_version;
	uint8_t receive_time_known;
	int64_t receive_seconds;
	int32_t receive_nanoseconds;
	/*
	 * A TSO packet's segment size and fragments (PACKET_BUF_TX_TSO);
	 * gso_size and frag_count are 0, and frags NULL, for every other
	 * packet.
	 */
	uint16_t gso_size;
	uint16_t frag_count;
	struct packet_buf_frag *frags;
	/*
	 * The TCP segments a received packet stands for after GRO merged the
	 * ones that followed it in the input queue onto it: they hang from
	 * gro_next in order, the IP length of its header counts all of them,
	 * and TCP input takes them apart again.  0 or 1 for a packet not
	 * merged, whose gro_next is NULL.
	 */
	uint16_t gro_segs;
	struct packet_buf *gro_next;
	/*
	 * The sender's completion of a packet it hands to a device that
	 * reports one (net-device.h, NET_DEVICE_CAP_TX_DONE).  The sender sets
	 * tx_done and tx_owner, then tx_bytes (not 0, with a release store);
	 * tx_done(tx_owner, tx_bytes) then runs once, at the first of
	 * net_device_tx_done, packet_buf_tx_done and the packet's last
	 * packet_buf_free, and tx_bytes is 0 from the moment it is taken.  It
	 * runs in the caller's context, perhaps an interrupt's, so it may
	 * take no sleeping lock and must not free what tx_owner names.
	 * tx_bytes is 0 for every packet not handed over so, and a copy of a
	 * packet does not take it.
	 */
	void (*tx_done)(void *owner, unsigned bytes);
	void *tx_owner;
	atomic_uint_t tx_bytes;
	void *control;
	void (
		*control_release)(
		void *);
};

#ifndef KERN_HEADER_DRIVER_ONLY
/* Pool setup; kernel only. */
void
packet_buf_pool_init(void);
#endif
void
packet_buf_checksum_finish(
	struct packet_buf *packet);
struct packet_buf *
packet_buf_alloc(
	size_t headroom);
struct packet_buf *
packet_buf_alloc_for(
	size_t headroom,
	size_t length,
	unsigned flags,
	int *error);
void
packet_buf_ref(
	struct packet_buf *packet);
void
packet_buf_free(
	struct packet_buf *packet);
size_t
packet_buf_headroom(
	const struct packet_buf *packet);
size_t
packet_buf_tailroom(
	const struct packet_buf *packet);
void *
packet_buf_push(
	struct packet_buf *packet,
	size_t length);
void *
packet_buf_pull(
	struct packet_buf *packet,
	size_t length);
void *
packet_buf_append(
	struct packet_buf *packet,
	size_t length);
int
packet_buf_trim(
	struct packet_buf *packet,
	size_t length);
struct packet_buf *
packet_buf_copy(
	const struct packet_buf *packet);
struct packet_buf *
packet_buf_copy_region(
	const struct packet_buf *packet,
	size_t offset,
	size_t length);
/* Runs a packet's sender completion (tx_done) now, unless it has run. */
void
packet_buf_tx_done(
	struct packet_buf *packet);
/* The bytes a packet sends, a TSO packet's fragments with its headers. */
size_t
packet_buf_total_length(
	const struct packet_buf *packet);
#ifndef KERN_HEADER_DRIVER_ONLY
/* Pool counters; kernel only. */
unsigned
packet_buf_in_use(void);
void
packet_buf_pool_usage(
	struct packet_buf_pool_usage *usage);
#endif
/*
 * The physical address of a packet's data (0 and the address, or ENOENT
 * when it is not known), for a driver that hands the bytes to its device
 * in place; the packet's storage is physically contiguous.
 */
int
packet_buf_physical(
	const struct packet_buf *packet,
	uint64_t *physical);

#endif
