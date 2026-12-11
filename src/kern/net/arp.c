/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Address resolution for IPv4 over Ethernet.
 *
 * A small cache maps a device and IPv4 address to a hardware address.
 * Every ARP packet received updates its sender's entry, a new entry is
 * made only from one for this host (a request for its address or the reply
 * to its own request, RFC 826's merge rule) or for a next hop it is
 * waiting for, so the chatter of a busy link does not push out the
 * entries in use.  Requests for a local address are answered, and a
 * waiting resolver retries the request a few times while sleeping on the
 * cache's wait queue.
 *
 * A sender that cannot wait (an answer from the input path, a TCP
 * segment) leaves its packet with arp_output, which holds a few packets
 * for each next hop being resolved, as BSD's hold queue does, and sends
 * them when the reply arrives; the oldest is dropped for a newer one, and
 * the packets of a next hop that has not answered in time are dropped.
 */

#include "kern/net/ethernet.h"
#include "kern/net/inet-socket.h"
#include "kern/net/net-device.h"
#include "kern/net/packet-buf.h"
#include "kern/clock.h"
#include "kern/lock.h"
#include "kern/sched.h"
#include "kern/thread.h"
#include "internal.h"
#include "wire.h"
#include <kern/kcrt.h>

#include <uapi/netinet.h>
#include <uapi/errno.h>

#define ARP_CACHE_MAX 16U
#define ARP_HARDWARE_ETHERNET 1U
#define ARP_OPERATION_REQUEST 1U
#define ARP_OPERATION_REPLY 2U
#define ARP_RETRY_COUNT 4U
#define ARP_RETRY_TICKS kern_ms_to_ticks(250U)
#define ARP_HOLD_ADDRESSES 4U
#define ARP_HOLD_TICKS kern_ms_to_ticks(1000U)

/* The packets held for one next hop: a few where the pool is large, one where it is small. */
#if PACKET_BUF_POOL_COUNT >= 256U
#define ARP_HOLD_PACKETS 4U
#else
#define ARP_HOLD_PACKETS 1U
#endif

struct arp_entry {
	struct net_device *device;
	uint32_t address;
	uint8_t hardware[6];
	uint8_t valid;
};

/*
 * A next hop being resolved and the IPv4 packets that wait for it, oldest
 * first.  The entry holds its own device reference; a NULL device marks a
 * free entry.
 */
struct arp_hold {
	struct net_device *device;
	uint32_t address;
	uint64_t requested;
	uint64_t deadline;
	unsigned count;
	struct packet_buf *packets[ARP_HOLD_PACKETS];
};

static struct arp_entry cache[ARP_CACHE_MAX];
static unsigned replacement;
static struct spinlock cache_lock;
static struct wait_queue cache_waitq;

/* The packets waiting for their next hop, and the next entry to reuse when all are taken; under the cache lock. */
static struct arp_hold holds[ARP_HOLD_ADDRESSES];
static unsigned hold_replacement;

static int arp_lookup_locked(struct net_device *device, uint32_t address, uint8_t hardware[6]);
static void arp_learn(struct net_device *device, uint32_t address, const uint8_t hardware[6], int targeted);
static int arp_send(struct net_device *device, uint16_t operation, uint32_t target_address, const uint8_t target_hardware[6]);
static int arp_input(struct packet_buf *packet);
static struct arp_hold *arp_hold_find_locked(struct net_device *device, uint32_t address);
static void arp_hold_take_locked(struct arp_hold *hold, struct packet_buf **packets, unsigned *packet_count, struct net_device **devices, unsigned *device_count);
static void arp_hold_expire_locked(uint64_t now, struct packet_buf **packets, unsigned *packet_count, struct net_device **devices, unsigned *device_count);
static void arp_hold_send(struct net_device *device, const uint8_t hardware[6], struct packet_buf **packets, unsigned count);

/*
 * Drops every cache entry of a device that is going away.
 *
 * The device references are released outside the cache lock.
 */
void
arp_purge_device(
	struct net_device *device)
{
	struct net_device *references[ARP_CACHE_MAX + ARP_HOLD_ADDRESSES];
	struct packet_buf *held[ARP_HOLD_ADDRESSES * ARP_HOLD_PACKETS];
	unsigned count;
	unsigned held_count;
	unsigned index;
	unsigned long irq;

	count = 0;
	held_count = 0;

	/* Ignores a missing device. */
	if (device == NULL)
		return;

	/* Clears the device's entries and held packets, collecting their references. */
	irq = spin_lock_irqsave(&cache_lock);

	for (index = 0; index < ARP_CACHE_MAX; index++) {
		if (!cache[index].valid || cache[index].device != device)
			continue;
		references[count++] = cache[index].device;
		kern_memset(&cache[index], 0, sizeof(cache[index]));
	}

	for (index = 0; index < ARP_HOLD_ADDRESSES; index++) {
		if (holds[index].device != device)
			continue;
		arp_hold_take_locked(&holds[index], held, &held_count,
				     references, &count);
	}

	if (count != 0)
		waitq_wake_all(&cache_waitq);

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Drops the held packets, which have nowhere to go. */
	for (index = 0; index < held_count; index++)
		packet_buf_free(held[index]);

	/* Releases the references. */
	for (index = 0; index < count; index++)
		net_device_release(references[index]);
}

/*
 * Sends an IPv4 packet to a next hop, holding it while the next hop is
 * being resolved.
 *
 * A resolved next hop (or a broadcast) takes the packet at once.  An
 * unresolved one is asked for, again once ARP_RETRY_TICKS have passed
 * since the last request, and the packet waits with at most
 * ARP_HOLD_PACKETS - 1 others for the reply, which sends them all; the
 * oldest is dropped for a newer one, and the packets of a next hop that
 * has not answered within ARP_HOLD_TICKS are dropped.  The packet is
 * always consumed.  A held packet reports success, as BSD's output does:
 * to the sender it is a frame that may yet be lost on the wire.
 */
int
arp_output(
	struct net_device *device,
	uint32_t address,
	struct packet_buf *packet)
{
	struct packet_buf *dropped[ARP_HOLD_ADDRESSES * ARP_HOLD_PACKETS];
	struct net_device *released[ARP_HOLD_ADDRESSES + 1U];
	struct arp_hold *hold;
	uint8_t hardware[6];
	uint64_t now;
	unsigned dropped_count;
	unsigned released_count;
	unsigned index;
	unsigned long irq;
	int referenced;
	int request;
	int live;
	int error;

	dropped_count = 0;
	released_count = 0;
	request = 0;

	/* Rejects a missing operand. */
	if (device == NULL || packet == NULL) {
		packet_buf_free(packet);
		return EINVAL;
	}

	/* A next hop that is known takes the packet at once. */
	error = arp_resolve(device, address, hardware);
	if (error == 0) {
		error = ethernet_output(device, hardware, ETHERNET_TYPE_IPV4,
					packet);
		if (error != 0)
			return error;

		/* Succeeded: the frame is on its way. */
		return 0;
	}

	/* Refuses a device that is gone or an operand the lookup refused. */
	if (error != ENOENT) {
		packet_buf_free(packet);
		return error;
	}

	/* Takes the reference a new hold entry keeps. */
	referenced = net_device_ref_live(device);
	if (!referenced) {
		packet_buf_free(packet);
		return ENODEV;
	}

	/* Holds the packet, unless the reply arrived meanwhile. */
	now = sched_ticks();
	irq = spin_lock_irqsave(&cache_lock);

	error = arp_lookup_locked(device, address, hardware);
	live = net_device_is_live(device);
	hold = NULL;
	if (error != 0 && live) {
		arp_hold_expire_locked(now, dropped, &dropped_count,
				       released, &released_count);
		hold = arp_hold_find_locked(device, address);
		if (hold == NULL) {
			/* A new next hop takes a free entry, else the next one round. */
			for (index = 0; index < ARP_HOLD_ADDRESSES; index++) {
				if (holds[index].device == NULL) {
					hold = &holds[index];
					break;
				}
			}

			if (hold == NULL) {
				hold = &holds[hold_replacement++ % ARP_HOLD_ADDRESSES];
				arp_hold_take_locked(hold, dropped, &dropped_count,
						     released, &released_count);
			}

			hold->device = device;
			hold->address = address;
			hold->requested = now;
			hold->deadline = now + ARP_HOLD_TICKS;
			hold->count = 0;
			request = 1;
		} else {
			/* A next hop already held keeps its own reference, and is asked again after a retry interval. */
			released[released_count++] = device;
			if (now - hold->requested >= ARP_RETRY_TICKS) {
				hold->requested = now;
				request = 1;
			}
		}

		/* A full queue drops its oldest packet for the newest. */
		if (hold->count == ARP_HOLD_PACKETS) {
			dropped[dropped_count++] = hold->packets[0];
			for (index = 1; index < ARP_HOLD_PACKETS; index++)
				hold->packets[index - 1U] = hold->packets[index];
			hold->count--;
		}

		hold->packets[hold->count++] = packet;
	} else {
		/* The packet is not held: the reference goes back. */
		released[released_count++] = device;
	}

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Drops what the hold let go of, and the references it no longer keeps. */
	for (index = 0; index < dropped_count; index++)
		packet_buf_free(dropped[index]);
	for (index = 0; index < released_count; index++)
		net_device_release(released[index]);

	/* A reply that arrived before the packet could be held lets it go at once. */
	if (hold == NULL) {
		if (error != 0) {
			/* The device went away meanwhile. */
			packet_buf_free(packet);
			return ENODEV;
		}

		error = ethernet_output(device, hardware, ETHERNET_TYPE_IPV4,
					packet);
		if (error != 0)
			return error;

		/* Succeeded: the frame is on its way. */
		return 0;
	}

	/* Asks for the next hop; a lost request is asked again by a later packet. */
	if (request)
		(void)arp_request(device, address);

	/* Succeeded: the packet waits for the reply. */
	return 0;
}

/*
 * Resolves an IPv4 address from the cache without waiting.
 *
 * The limited and the subnet broadcast resolve to the broadcast hardware
 * address; anything else must already be cached.
 */
int
arp_resolve(
	struct net_device *device,
	uint32_t address,
	uint8_t hardware[6])
{
	uint32_t local;
	uint32_t mask;
	uint32_t broadcast;
	unsigned long irq;
	int error;

	/* Rejects a missing operand or a device that is not live. */
	if (device == NULL || hardware == NULL)
		return EINVAL;
	if (!net_device_is_live(device))
		return ENODEV;

	/* A broadcast address resolves without the cache. */
	if (address == INADDR_BROADCAST ||
	    (inet_interface_address(device, &local, &mask, &broadcast) == 0 &&
	     address == broadcast)) {
		kern_memset(hardware, 0xff, 6);
		return 0;
	}

	/* Looks the address up in the cache. */
	irq = spin_lock_irqsave(&cache_lock);

	error = arp_lookup_locked(device, address, hardware);

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Reports why the lookup failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Resolves an IPv4 address, sending requests and waiting for the reply.
 *
 * Up to ARP_RETRY_COUNT requests are sent a quarter second apart.  A
 * signal interrupts the wait, and a caller without a thread cannot wait.
 */
int
arp_resolve_wait(
	struct net_device *device,
	uint32_t address,
	uint8_t hardware[6])
{
	unsigned attempt;
	uint64_t sequence;
	uint64_t deadline;
	unsigned long irq;
	int error;

	/* Rejects a missing operand. */
	if (device == NULL || hardware == NULL)
		return EINVAL;

	/* A cached address needs no request. */
	if (arp_resolve(device, address, hardware) == 0)
		return 0;

	/* Only a thread can wait for the reply. */
	if (thread_current() == NULL)
		return EAGAIN;

	/* Requests and waits, re-checking the cache around every step. */
	for (attempt = 0; attempt < ARP_RETRY_COUNT; attempt++) {
		irq = spin_lock_irqsave(&cache_lock);
		if (arp_lookup_locked(device, address, hardware) == 0) {
			spin_unlock_irqrestore(&cache_lock, irq);
			return 0;
		}

		sequence = waitq_sequence(&cache_waitq);
		spin_unlock_irqrestore(&cache_lock, irq);

		/* Sends the request with the lock dropped. */
		error = arp_request(device, address);
		if (error != 0)
			return error;

		/* Sleeps until the cache changes or the retry interval expires. */
		irq = spin_lock_irqsave(&cache_lock);
		if (arp_lookup_locked(device, address, hardware) == 0) {
			spin_unlock_irqrestore(&cache_lock, irq);
			return 0;
		}

		deadline = sched_ticks() + ARP_RETRY_TICKS;
		error = waitq_sleep(&cache_waitq, &cache_lock, sequence,
		    deadline, WAITQ_INTERRUPTIBLE);
		if (arp_lookup_locked(device, address, hardware) == 0) {
			spin_unlock_irqrestore(&cache_lock, irq);
			return 0;
		}

		spin_unlock_irqrestore(&cache_lock, irq);
		if (error == EINTR)
			return EINTR;
	}

	/* Reports a host that never answered. */
	return EHOSTUNREACH;
}

/*
 * Broadcasts an ARP request for an IPv4 address.
 */
int
arp_request(
	struct net_device *device,
	uint32_t address)
{
	int error;

	/* Reports why the send failed. */
	error = arp_send(device, ARP_OPERATION_REQUEST, address, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Initializes the cache and registers ARP with Ethernet.
 */
int
arp_init(
	void)
{
	unsigned index;
	int error;

	/* Releases the devices of any entries left from a previous init. */
	for (index = 0; index < ARP_CACHE_MAX; index++) {
		if (cache[index].valid && cache[index].device != NULL)
			net_device_release(cache[index].device);
	}

	/* Starts with an empty cache and nothing held. */
	kern_memset(cache, 0, sizeof(cache));
	replacement = 0;
	kern_memset(holds, 0, sizeof(holds));
	hold_replacement = 0;
	spin_init(&cache_lock, LOCK_RANK_NETWORK, "ARP cache");
	waitq_init(&cache_waitq, "ARP resolution");

	/* Receives ARP frames from Ethernet. */

	/* Reports why the registration failed. */
	error = ethernet_protocol_register(ETHERNET_TYPE_ARP, arp_input);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Finds a cached hardware address; the caller holds the cache lock. */
static int
arp_lookup_locked(
	struct net_device *device,
	uint32_t address,
	uint8_t hardware[6])
{
	unsigned index;

	/* Searches for a valid entry of the device and address. */
	for (index = 0; index < ARP_CACHE_MAX; index++) {
		if (cache[index].valid &&
		    cache[index].device == device &&
		    cache[index].address == address) {
			kern_memcpy(hardware, cache[index].hardware, 6);
			return 0;
		}
	}

	/* Reports a missing entry. */
	return ENOENT;
}

/*
 * Records a hardware address learned from a received ARP packet: an
 * entry that is there is updated; a new one is made when the packet was
 * for this host (targeted) or packets wait for the address.
 */
static void
arp_learn(
	struct net_device *device,
	uint32_t address,
	const uint8_t hardware[6],
	int targeted)
{
	struct net_device *release_device;
	struct net_device *hold_devices[1];
	struct packet_buf *held[ARP_HOLD_PACKETS];
	struct arp_hold *hold;
	unsigned held_count;
	unsigned hold_device_count;
	unsigned index;
	unsigned slot;
	unsigned long irq;
	uint64_t now;
	int insert_reference;
	int expired;

	release_device = NULL;
	slot = ARP_CACHE_MAX;
	insert_reference = 1;
	held_count = 0;
	hold_device_count = 0;
	expired = 0;

	/* Ignores an unspecified address or a device that is not live. */
	if (address == 0 || !net_device_ref_live(device))
		return;

	irq = spin_lock_irqsave(&cache_lock);

	/*
	 * Serializes the final live-state check with cache publication.  If
	 * GONE wins first, its purge may already have run; if it wins after
	 * this check, its purge waits for cache_lock and observes this entry.
	 */
	if (!net_device_is_live(device)) {
		spin_unlock_irqrestore(&cache_lock, irq);
		net_device_release(device);
		return;
	}

	/* Reuses the existing entry, else the first free slot. */
	for (index = 0; index < ARP_CACHE_MAX; index++) {
		if (cache[index].valid &&
		    cache[index].device == device &&
		    cache[index].address == address) {
			slot = index;
			insert_reference = 0;
			break;
		}

		if (!cache[index].valid && slot == ARP_CACHE_MAX)
			slot = index;
	}

	/* A new address is learned only when the packet was for this host or packets wait for it. */
	hold = arp_hold_find_locked(device, address);
	if (insert_reference && !targeted && hold == NULL) {
		spin_unlock_irqrestore(&cache_lock, irq);
		net_device_release(device);
		return;
	}

	/* With no free slot, replaces entries round-robin. */
	if (slot == ARP_CACHE_MAX)
		slot = replacement++ % ARP_CACHE_MAX;
	if (insert_reference && cache[slot].valid)
		release_device = cache[slot].device;

	/* Publishes the entry and wakes the waiting resolvers. */
	cache[slot].device = device;
	cache[slot].address = address;
	kern_memcpy(cache[slot].hardware, hardware, 6);
	cache[slot].valid = 1;
	waitq_wake_all(&cache_waitq);

	/* Takes the packets that waited for this address, unless they waited too long. */
	if (hold != NULL) {
		now = sched_ticks();
		if (now >= hold->deadline)
			expired = 1;
		arp_hold_take_locked(hold, held, &held_count, hold_devices,
				     &hold_device_count);
	}

	spin_unlock_irqrestore(&cache_lock, irq);

	/* Sends the packets that waited, or drops the ones that waited too long. */
	if (expired) {
		for (index = 0; index < held_count; index++)
			packet_buf_free(held[index]);
	} else {
		arp_hold_send(device, hardware, held, held_count);
	}

	/* Keeps one reference per entry: drops ours or the replaced one, and the hold's. */
	if (!insert_reference)
		net_device_release(device);
	if (release_device != NULL)
		net_device_release(release_device);
	for (index = 0; index < hold_device_count; index++)
		net_device_release(hold_devices[index]);
}

/* Finds the packets held for a next hop; the caller holds the cache lock. */
static struct arp_hold *
arp_hold_find_locked(
	struct net_device *device,
	uint32_t address)
{
	unsigned index;

	/* Searches the entries in use for the device and address. */
	for (index = 0; index < ARP_HOLD_ADDRESSES; index++) {
		if (holds[index].device == device &&
		    holds[index].address == address)
			return &holds[index];
	}

	/* Reports a next hop nothing waits for. */
	return NULL;
}

/*
 * Empties a hold entry into the caller's lists of packets and device
 * references, to be sent or freed after the cache lock is dropped; the
 * caller holds the cache lock.
 */
static void
arp_hold_take_locked(
	struct arp_hold *hold,
	struct packet_buf **packets,
	unsigned *packet_count,
	struct net_device **devices,
	unsigned *device_count)
{
	unsigned index;

	/* A free entry has nothing to give. */
	if (hold->device == NULL)
		return;

	/* Moves the packets out, oldest first. */
	for (index = 0; index < hold->count; index++)
		packets[(*packet_count)++] = hold->packets[index];

	/* Moves the reference out and frees the entry. */
	devices[(*device_count)++] = hold->device;
	kern_memset(hold, 0, sizeof(*hold));
}

/*
 * Empties every hold entry whose next hop has not answered in time; the
 * caller holds the cache lock.
 */
static void
arp_hold_expire_locked(
	uint64_t now,
	struct packet_buf **packets,
	unsigned *packet_count,
	struct net_device **devices,
	unsigned *device_count)
{
	unsigned index;

	/* Takes the packets and references of the entries past their deadline. */
	for (index = 0; index < ARP_HOLD_ADDRESSES; index++) {
		if (holds[index].device == NULL || now < holds[index].deadline)
			continue;
		arp_hold_take_locked(&holds[index], packets, packet_count,
				     devices, device_count);
	}
}

/* Sends the packets that waited for a next hop now resolved, oldest first. */
static void
arp_hold_send(
	struct net_device *device,
	const uint8_t hardware[6],
	struct packet_buf **packets,
	unsigned count)
{
	unsigned index;

	/* Hands every packet to Ethernet; a refused one is lost as on the wire. */
	for (index = 0; index < count; index++)
		(void)ethernet_output(device, hardware, ETHERNET_TYPE_IPV4,
				      packets[index]);
}

/* Sends an ARP request or reply; a reply goes to the target's address. */
static int
arp_send(
	struct net_device *device,
	uint16_t operation,
	uint32_t target_address,
	const uint8_t target_hardware[6])
{
	static const uint8_t broadcast[6] =
	    { 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU };
	struct packet_buf *packet;
	struct arp_wire *arp;
	const uint8_t *destination;
	uint32_t source;
	int error;

	/* The device must have an address to answer with. */
	if (inet_interface_address(device, &source, NULL, NULL) != 0)
		return EADDRNOTAVAIL;

	/* Allocates the packet. */
	packet = packet_buf_alloc(PACKET_BUF_DEFAULT_HEADROOM);
	if (packet == NULL)
		return ENOBUFS;
	arp = packet_buf_append(packet, sizeof(*arp));
	if (arp == NULL) {
		packet_buf_free(packet);
		return ENOBUFS;
	}

	/* Fills the Ethernet/IPv4 ARP body. */
	kern_memset(arp, 0, sizeof(*arp));
	wire_put16(arp->hardware_type, ARP_HARDWARE_ETHERNET);
	wire_put16(arp->protocol_type, ETHERNET_TYPE_IPV4);
	arp->hardware_length = 6;
	arp->protocol_length = 4;
	wire_put16(arp->operation, operation);
	kern_memcpy(arp->sender_hardware, device->hwaddr, 6);
	wire_put32(arp->sender_protocol, source);
	if (target_hardware != NULL)
		kern_memcpy(arp->target_hardware, target_hardware, 6);
	wire_put32(arp->target_protocol, target_address);

	/* A request is broadcast; a reply goes to the requester. */
	destination = broadcast;
	if (target_hardware != NULL)
		destination = target_hardware;

	/* Reports why the send failed. */
	error = ethernet_output(device, destination, ETHERNET_TYPE_ARP, packet);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Receives an ARP packet: learns the sender and answers a request for us. */
static int
arp_input(
	struct packet_buf *packet)
{
	const struct arp_wire *arp;
	uint16_t operation;
	uint32_t sender;
	uint32_t target;
	uint32_t local;
	int targeted;
	int error;

	/* Drops a packet without a device or a complete body. */
	if (packet == NULL ||
	    packet->device == NULL ||
	    packet->length < sizeof(*arp)) {
		packet_buf_free(packet);
		return EINVAL;
	}

	/* Drops anything but Ethernet/IPv4 ARP. */
	arp = (const struct arp_wire *)packet->data;
	if (wire_get16(arp->hardware_type) != ARP_HARDWARE_ETHERNET ||
	    wire_get16(arp->protocol_type) != ETHERNET_TYPE_IPV4 ||
	    arp->hardware_length != 6 ||
	    arp->protocol_length != 4) {
		packet_buf_free(packet);
		return EINVAL;
	}

	/* Reads the operation and the addresses. */
	operation = wire_get16(arp->operation);
	sender = wire_get32(arp->sender_protocol);
	target = wire_get32(arp->target_protocol);

	/* A packet for the device's own address is for this host. */
	error = inet_interface_address(packet->device, &local, NULL, NULL);
	targeted = 0;
	if (error == 0 && target == local)
		targeted = 1;

	/* Learns the sender: an update from every packet, a new entry from one for this host. */
	arp_learn(packet->device, sender, arp->sender_hardware, targeted);

	/* Answers a request for the device's own address. */
	if (operation == ARP_OPERATION_REQUEST && targeted)
		(void)arp_send(packet->device, ARP_OPERATION_REPLY, sender,
		    arp->sender_hardware);
	packet_buf_free(packet);

	/* Reports an unknown operation as invalid. */
	if (operation == ARP_OPERATION_REQUEST)
		return 0;
	if (operation == ARP_OPERATION_REPLY)
		return 0;
	return EINVAL;
}
