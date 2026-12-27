/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Network device
 */

#ifndef KERN_KERN_NET_NET_DEVICE_H
#define KERN_KERN_NET_NET_DEVICE_H

#include <kern/atomic.h>
#include <kern/net/packet-buf.h>
#include <stddef.h>
#include <stdint.h>

#define NET_DEVICE_NAME_MAX 16U
#define NET_DEVICE_HWADDR_MAX 8U
#define NET_DEVICE_MAX 8U

#ifndef KERN_HEADER_DRIVER_ONLY
/* Interface state flags; kernel only. */
#define NET_DEVICE_UP 0x00000001U
#define NET_DEVICE_RUNNING 0x00000002U
#endif
#define NET_DEVICE_BROADCAST 0x00000004U
#define NET_DEVICE_MULTICAST 0x00000008U
#ifndef KERN_HEADER_DRIVER_ONLY
/* Loopback flag; kernel only. */
#define NET_DEVICE_LOOPBACK 0x00000010U
#endif

#define NET_DEVICE_CAP_WLAN 0x00000001U
/*
 * The device computes the IPv4 header's and the TCP checksum of an IPv4
 * frame it sends (packet-buf.h, PACKET_BUF_TX_CSUM_TCP), for frames up to
 * its MTU.
 */
#define NET_DEVICE_CAP_TX_CSUM_IPV4_TCP 0x00000002U
#ifndef KERN_HEADER_DRIVER_ONLY
/* IPv6 checksum capability; kernel only. */
/*
 * The device computes the TCP checksum of an IPv6 frame it sends
 * (PACKET_BUF_TX_CSUM_TCP without PACKET_BUF_TX_CSUM_IPV4), for frames up
 * to its MTU.
 */
#define NET_DEVICE_CAP_TX_CSUM_IPV6_TCP 0x00000004U
#endif
/*
 * The device sends a frame made of several pieces of memory: a TSO
 * packet's headers and the fragments it lends (packet-buf.h), as one
 * frame of several descriptors.
 */
#define NET_DEVICE_CAP_SG 0x00000008U
/*
 * The device cuts a TSO packet (PACKET_BUF_TX_TSO) of IPv4 (TSO4) or
 * IPv6 (TSO6) TCP into segments of gso_size payload bytes: each with the
 * headers, its IP length (and IPv4 identification) and TCP sequence number
 * advanced, the checksums filled, and FIN and PSH only on the last.  The
 * TCP checksum field holds the pseudo-header's partial sum without the
 * length.  Only a device that also has NET_DEVICE_CAP_SG and the transmit
 * checksum of that IP version advertises it; tso_max_bytes and
 * tso_max_segments bound what it is given.
 */
#define NET_DEVICE_CAP_TSO4 0x00000010U
#ifndef KERN_HEADER_DRIVER_ONLY
/* IPv6 TSO capability; kernel only. */
#define NET_DEVICE_CAP_TSO6 0x00000020U
#endif
#ifndef KERN_HEADER_DRIVER_ONLY
/* TSO ECN capability; kernel only. */
/*
 * The device keeps a TSO packet's CWR on its first segment only (RFC 3168
 * section 6.1.2 asks for CWR on one segment); without it, TCP sends CWR in
 * a segment of its own size.
 */
#define NET_DEVICE_CAP_TSO_ECN 0x00000040U
#endif
/*
 * The driver gives back every packet its transmit accepted through
 * net_device_tx_done, as soon as the device no longer reads it: from its
 * transmit completion or reclaim (which a completion interrupt runs, so a
 * packet is not kept until the next frame arrives), and at its close and
 * reset.  TCP bounds what one connection keeps queued in such a device
 * (TCP Small Queues); through a device without it, nothing is bounded.
 */
#define NET_DEVICE_CAP_TX_DONE 0x00000080U

/*
 * The smallest MTU an interface may be set to, the IPv6 minimum link MTU
 * (RFC 8200 section 5), so turning IPv6 on later never finds a link too
 * small; and the largest, a 9000-byte jumbo frame where the packet pool
 * has jumbo packets to hold one, else Ethernet's 1500.
 */
#define NET_MTU_MIN 1280U
#if PACKET_BUF_JUMBO_COUNT != 0U
#define NET_MTU_MAX 9000U
#else
#define NET_MTU_MAX 1500U
#endif

struct packet_buf;
struct net_device;

struct net_device_ops {
	int (*open)(struct net_device *device);
	/* Stop I/O producers and drain callbacks synchronously.  close must not
	 * free driver_data; outstanding net_device references may still use it. */
	void (*close)(struct net_device *device);
	int (*transmit)(struct net_device *device, struct packet_buf *packet);
	unsigned (*poll_receive)(struct net_device *device, unsigned budget);
	/* Thread-context and non-reentrant.  The callback must not retain argument,
	 * recursively call net_device_ioctl(), or synchronously call
	 * net_device_close(), net_device_gone(), or net_device_shutdown_all(): those
	 * lifecycle paths may join this admission. */
	int (*ioctl)(struct net_device *device, unsigned long request,
		     void *argument);
	/* Optional final owner for dynamically allocated driver state.  This is
	 * called only after close has returned and the last net_device reference
	 * has retired.  It may free driver_data, but must not access device. */
	void (*release)(void *driver_data);
	/*
	 * Optional.  Thread context, admitted like ioctl (joined by close, gone
	 * and shutdown_all), with the device open or not.  The driver checks
	 * the new MTU against what its hardware takes and returns 0 or an
	 * errno (EBUSY when it needs the device closed first).  device->mtu
	 * still holds the old value during the call; nothing the driver sized
	 * at open may depend on device->mtu.
	 */
	int (*set_mtu)(struct net_device *device, unsigned mtu);
};

struct net_device {
	char name[NET_DEVICE_NAME_MAX];
	unsigned ifindex;
	uint64_t generation;
	unsigned flags;
	unsigned mtu;
	/*
	 * The largest MTU the driver takes (0 at create: mtu, which cannot
	 * grow) and the MTU the device was created with, which SIOCSIFMTU's 0
	 * restores.  The driver sets mtu_max before create; mtu is written
	 * under the registry lock by net_device_set_mtu and read without it.
	 */
	unsigned mtu_max;
	unsigned mtu_default;
	/*
	 * The link's speed in megabits a second, as the driver last heard it
	 * from the hardware (a CDC NCM or ECM speed notification); 0 while it
	 * is not known.  The driver writes it, SIOCGIFSTATS reads it.
	 */
	uint32_t link_mbps;
	/*
	 * The largest TSO packet the device takes, headers included, and the
	 * most segments it cuts one into; 0 for a device without TSO.  The
	 * driver sets them before create, with the capabilities.
	 */
	uint32_t tso_max_bytes;
	uint32_t tso_max_segments;
	uint8_t hwaddr[NET_DEVICE_HWADDR_MAX];
	uint8_t hwaddr_len;
	unsigned capabilities;
	const struct net_device_ops *ops;
	void *driver_data;
	unsigned open_count;
	refcount_t refs;
	unsigned state;
	unsigned carrier;
	unsigned destroy_pending;
	unsigned reclaiming;
	unsigned opening;
	unsigned closing;
	unsigned poll_scheduled;
	unsigned poll_active;
	unsigned ioctl_active;
	uint64_t rx_packets;
	uint64_t rx_bytes;
	uint64_t rx_errors;
	uint64_t rx_dropped;
	uint64_t tx_packets;
	uint64_t tx_bytes;
	uint64_t tx_errors;
	uint64_t tx_dropped;
	struct net_device *next;
};

#ifndef KERN_HEADER_DRIVER_ONLY
/* Registry setup; kernel only. */
void net_device_registry_init(void);
#endif
struct net_device *net_device_alloc(void);
int net_device_create(struct net_device *device);
/* Thread-context teardown barrier.  The device becomes unobservable before
 * this joins open, close, poll, and admitted ioctl callbacks.  If IRQs were
 * already disabled, EWOULDBLOCK is returned without changing registry or
 * lifecycle state. */
int net_device_gone(struct net_device *device);
#ifndef KERN_HEADER_DRIVER_ONLY
/* Terminal shutdown; kernel only. */
/* Thread-context terminal shutdown removes every live device and synchronously
 * retires all of its open references before returning.  If IRQs were already
 * disabled, EWOULDBLOCK is returned without stopping or changing the
 * registry. */
int net_device_shutdown_all(void);
#endif
void net_device_destroy(struct net_device *device);
/*
 * Lookup functions return an owned reference.
 */
struct net_device *net_device_find_ref(const char *name);
#ifndef KERN_HEADER_DRIVER_ONLY
/* Lookups by index and count; kernel only. */
struct net_device *net_device_find_by_index_ref(unsigned ifindex);
struct net_device *net_device_at_ref(unsigned index);
unsigned net_device_count(void);
#endif
void net_device_ref(struct net_device *device);
#ifndef KERN_HEADER_DRIVER_ONLY
/* Live reference; kernel only. */
int net_device_ref_live(struct net_device *device);
#endif
void net_device_release(struct net_device *device);
#ifndef KERN_HEADER_DRIVER_ONLY
/* Liveness and flags; kernel only. */
int net_device_is_live(const struct net_device *device);
unsigned net_device_flags_get(const struct net_device *device);
#endif
int net_device_set_carrier(struct net_device *device, int carrier);
int net_device_carrier(const struct net_device *device);
#ifndef KERN_HEADER_DRIVER_ONLY
/* Running test; kernel only. */
int net_device_running(const struct net_device *device);
#endif
int net_device_open(struct net_device *device);
/* The final close may yield while an in-flight poll callback retires.  A final
 * close requested with IRQs already disabled is conservatively deferred. */
void net_device_close(struct net_device *device);
#ifndef KERN_HEADER_DRIVER_ONLY
/* Transmit, ioctl, MTU and polling calls; kernel only. */
int net_device_transmit(struct net_device *device, struct packet_buf *packet);
/* Run one thread-context driver ioctl against a kernel-owned request buffer.
 * This is the only supported driver-ioctl entry point: it admits the callback
 * under the common lifecycle gate and final close/removal joins it before
 * retiring driver_data.  IRQ-disabled callers receive EWOULDBLOCK without
 * admission.  The callback must not retain argument, recursively call
 * net_device_ioctl(), or synchronously call net_device_close(),
 * net_device_gone(), or net_device_shutdown_all(), because those lifecycle
 * paths may wait on this admission. */
int net_device_ioctl(struct net_device *device, unsigned long request,
		     void *argument);
unsigned net_device_capabilities_get(const struct net_device *device);
/*
 * Thread context.  Sets the device's MTU (0: the one it was created with)
 * between NET_MTU_MIN and mtu_max (which a driver keeps within
 * NET_MTU_MAX), open or not, through the driver's set_mtu admitted like an
 * ioctl, and posts the change.  EINVAL for a value outside, EBUSY while the
 * device opens or closes, ENODEV for a device that is gone, or the driver's
 * errno.
 */
int net_device_set_mtu(struct net_device *device, unsigned mtu);
/* Whether any device has a poll scheduled; read without the registry lock. */
int net_device_poll_wanted(void);
/*
 * The longest frame, from its Ethernet header on, the stack hands the
 * device: the header and the MTU, within one frame's storage after the
 * default headroom (PACKET_BUF_FRAME_STORAGE_SIZE).  The loopback device's
 * packets stay standard ones.
 */
size_t net_device_frame_max(const struct net_device *device);
#endif
/* Record one genuine terminal failure reported after transmit accepted a
 * packet. Accepted packet/byte counters remain unchanged and this does not
 * classify the packet as dropped. The driver owns exactly-once publication. */
void net_device_tx_error(struct net_device *device);
/*
 * Gives back a packet the driver's transmit accepted, once the device no
 * longer reads it (sent, failed, or dropped at close or reset), and drops
 * the driver's reference on it.  It runs the sender's completion of the
 * packet (packet-buf.h, tx_done) if that has not run.  Any context; the
 * driver calls it with none of its own locks held, as it frees packets.
 * A packet transmit refused is freed with packet_buf_free, as before.
 */
void net_device_tx_done(struct net_device *device, struct packet_buf *packet);
void net_device_receive(struct net_device *device, struct packet_buf *packet);
void net_device_schedule_poll(struct net_device *device);
#ifndef KERN_HEADER_DRIVER_ONLY
/* Polling; kernel only. */
unsigned net_device_poll(struct net_device *device, unsigned budget);
int net_device_poll_pending(struct net_device *device);
#endif

#endif
