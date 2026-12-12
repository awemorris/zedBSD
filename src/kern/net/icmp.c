/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * ICMP and raw ICMP sockets.
 *
 * Echo requests are answered in place.  Every ICMP packet is also copied,
 * with its IP header, to the raw sockets whose local and remote address
 * filters match, and a raw socket sends messages with the checksum
 * filled in.
 *
 * The raw ICMPv6 sockets (AF_INET6, IPPROTO_ICMPV6) are the
 * same sockets of the second family: every ICMPv6 message is copied to
 * them without its IPv6 header (RFC 3542 section 3), and they send
 * messages whose checksum, over the IPv6 pseudo-header, is filled in.
 * One that asks with IPV6_RECVHOPLIMIT gets the hop limit
 * each message came with through recvmsg.
 */

#include "kern/net/inet-socket.h"
#include "kern/net/byteorder.h"
#include "kern/net/net-device.h"
#include "kern/net/packet-buf.h"
#include "kern/clock.h"
#include "kern/kmem.h"
#include "internal.h"
#include "ipv6.h"
#include "wire.h"
#include <kern/kcrt.h>

#include <uapi/netinet.h>
#include <uapi/errno.h>

#define ICMP_ECHO_REPLY   0U
#define ICMP_ECHO_REQUEST 8U

/* Destination unreachable, and its code for a packet too big for a hop with DF set (RFC 792, RFC 1191). */
#define ICMP_UNREACHABLE		3U
#define ICMP_UNREACHABLE_NEEDS_FRAGMENT	4U

/* The ICMP header and the word after it (unused, and the next hop's MTU) before the quoted packet. */
#define ICMP_ERROR_HEADER	8U

/* The bytes of a quoted TCP segment that name it: the ports and the sequence number. */
#define ICMP_QUOTED_TCP		8U

/* The destinations whose IPv4 path MTU is remembered. */
#define ICMP_PATHS_MAX		16U

/*
 * How long a path MTU is kept before the link's is tried again (RFC 1191
 * section 6.3 suggests 10 minutes).
 */
#define ICMP_PATH_MTU_MS	600000U

/*
 * The least path MTU taken: a smaller one reported is taken as this, as
 * Linux takes no less than its net.ipv4.route.min_pmtu, so that a forged
 * message cannot make a connection send tiny segments.
 *
 * Value referenced: Linux 6.12 net/ipv4/route.c (the default of
 * ip_rt_min_pmtu, 512 + 20 + 20).
 */
#define ICMP_PATH_MTU_MIN	552U

/* A destination's path MTU and when it is forgotten (0: a free entry). */
struct icmp_path {
	uint32_t destination;
	unsigned mtu;
	uint64_t expires_ms;
};

/*
 * A raw ICMP or ICMPv6 socket: its inet part, the next in the registry,
 * and whether it asked for the hop limit of each message (IPV6_RECVHOPLIMIT;
 * written by its setsockopt, read as messages are copied to it).
 */
struct icmp_endpoint {
	struct inet_socket inet;
	struct icmp_endpoint *next;
	int receive_hop_limit;
};

static struct icmp_endpoint *icmp_sockets;
static struct spinlock icmp_registry_lock;

/* The IPv4 path MTUs, under their own lock. */
static struct spinlock icmp_path_lock;
static struct icmp_path icmp_paths[ICMP_PATHS_MAX];

/*
 * The MTUs a router that does not say the next hop's (an MTU of 0, before
 * RFC 1191) is taken to have met: the next of them below the packet it
 * refused.
 *
 * Values referenced: RFC 1191 section 7 (table 7-1, the plateaus).
 */
static const unsigned icmp_mtu_plateaus[] = {
	32000U, 17914U, 8166U, 4352U, 2002U, 1492U, 1006U, 508U, 296U, 68U
};

static struct icmp_endpoint *icmp_endpoint(struct socket *socket);
static int icmp_bind(struct socket *socket, const struct sockaddr *address, socklen_t length);
static int icmp_connect(struct socket *socket, const struct sockaddr *address, socklen_t length, unsigned io_flags);
static ssize_t icmp_sendto(struct socket *socket, const void *buffer, size_t length, int flags, const struct sockaddr *address, socklen_t address_length);
static ssize_t icmp_recvfrom(struct socket *socket, void *buffer, size_t length, int flags, struct sockaddr *address, socklen_t *address_length);
static ssize_t icmp_recvfrom_info(struct socket *socket, void *buffer, size_t length, int flags, struct sockaddr *address, socklen_t *address_length, struct socket_receive_info *info);
static int icmp_setsockopt(struct socket *socket, int level, int option, const void *value, socklen_t length);
static int icmp_getsockopt(struct socket *socket, int level, int option, void *value, socklen_t *length);
static int icmp_getsockname(struct socket *socket, struct sockaddr *address, socklen_t *length);
static int icmp_getpeername(struct socket *socket, struct sockaddr *address, socklen_t *length);
static void icmp_close(struct socket *socket);
static void icmp_deliver(struct packet_buf *packet, uint32_t source, uint32_t destination);
static void icmp_needs_fragment(const struct packet_buf *packet);
static int icmp_path_mtu_note(uint32_t destination, unsigned mtu);
static int icmp_input(struct packet_buf *packet, uint32_t source, uint32_t destination);
static int icmp_register(int protocol, struct socket **result);
static ssize_t icmp6_sendto(struct icmp_endpoint *endpoint, const void *buffer, size_t length, const struct sockaddr *address, socklen_t address_length);
static int icmp6_accepts(const struct icmp_endpoint *endpoint, const struct in6_addr *source, const struct in6_addr *destination);

static const struct socket_ops icmp_ops = {
	.bind = icmp_bind,
	.connect = icmp_connect,
	.sendto = icmp_sendto,
	.recvfrom = icmp_recvfrom,
	.recvfrom_info = icmp_recvfrom_info,
	.setsockopt = icmp_setsockopt,
	.getsockopt = icmp_getsockopt,
	.getsockname = icmp_getsockname,
	.getpeername = icmp_getpeername,
	.ioctl = inet_socket_ioctl,
	.close = icmp_close,
};

/*
 * Creates a raw ICMP socket.
 */
int
icmp_socket_create(
	int protocol,
	struct socket **result)
{
	int error;

	/* Rejects a missing result or another protocol. */
	if (result == NULL || (protocol != 0 && protocol != IPPROTO_ICMP))
		return EPROTONOSUPPORT;

	/* Reports why the socket could not be made. */
	error = icmp_register(IPPROTO_ICMP, result);
	if (error != 0)
		return error;

	/* Succeeded: the created socket. */
	return 0;
}

/*
 * Creates a raw ICMPv6 socket; the caller makes it an
 * AF_INET6 one.
 */
int
icmp6_socket_create(
	int protocol,
	struct socket **result)
{
	int error;

	/* Rejects a missing result or another protocol. */
	if (result == NULL || (protocol != 0 && protocol != IPPROTO_ICMPV6))
		return EPROTONOSUPPORT;

	/* Reports why the socket could not be made. */
	error = icmp_register(IPPROTO_ICMPV6, result);
	if (error != 0)
		return error;

	/* Succeeded: the created socket. */
	return 0;
}

/*
 * Queues a copy of an ICMPv6 message (from its ICMPv6 header, without the
 * IPv6 one) on every raw ICMPv6 socket whose addresses match, named by
 * its sender with the interface of a link-local one.
 */
void
icmp6_raw_deliver(
	struct packet_buf *packet,
	const struct in6_addr *source,
	const struct in6_addr *destination)
{
	struct icmp_endpoint *endpoint;
	struct icmp_endpoint *snapshot[SOCKET_BROADCAST_MAX];
	const struct ipv6_wire *header;
	struct packet_buf *copy;
	unsigned count;
	unsigned index;
	unsigned arrived;
	unsigned long irq;
	int referenced;
	int accepts;

	count = 0;

	/* References every ICMPv6 socket under the registry lock. */
	irq = spin_lock_irqsave(&icmp_registry_lock);

	for (endpoint = icmp_sockets; endpoint != NULL; endpoint = endpoint->next) {
		/* Stops at a full snapshot, which creation keeps from happening. */
		if (count >= SOCKET_BROADCAST_MAX)
			break;

		/* Only the second family's sockets, and not one whose closing has begun. */
		if (endpoint->inet.family != AF_INET6)
			continue;
		referenced = socket_tryref(&endpoint->inet.socket);
		if (!referenced)
			continue;

		/* Keeps the referenced socket in the snapshot. */
		snapshot[count] = endpoint;
		count++;
	}

	spin_unlock_irqrestore(&icmp_registry_lock, irq);

	/* The interface it came in on, for a link-local sender's name. */
	arrived = 0;
	if (packet->device != NULL)
		arrived = packet->device->ifindex;

	/* Queues a copy on each socket whose addresses match. */
	for (index = 0; index < count; index++) {
		/* Skips a socket bound or connected to other addresses. */
		endpoint = snapshot[index];
		accepts = icmp6_accepts(endpoint, source, destination);
		if (!accepts) {
			socket_release(&endpoint->inet.socket);
			continue;
		}

		/* Copies the message. */
		copy = packet_buf_copy_region(packet, (size_t)(packet->data - packet->storage), packet->length);
		if (copy == NULL) {
			socket_release(&endpoint->inet.socket);
			continue;
		}

		/* The hop limit it came with, for a socket that asked. */
		if (endpoint->receive_hop_limit && packet->l3_offset != PACKET_OFFSET_NONE) {
			header = (const struct ipv6_wire *)(packet->storage + packet->l3_offset);
			copy->hop_limit = header->hop_limit;
			copy->hop_limit_known = 1;
		}

		/* Names the sender, keeps what the socket asked to be given of it (IPV6_RECVTCLASS, SO_TIMESTAMP), and queues the copy. */
		copy->l3_offset = PACKET_OFFSET_NONE;
		copy->l4_offset = 0;
		inet_socket_peer_name(&endpoint->inet, 0, source, arrived, 0, copy->source_address, &copy->source_length);
		inet_socket_receive_note(&endpoint->inet, packet, copy);
		(void)socket_enqueue_packet(&endpoint->inet.socket, copy);
		socket_release(&endpoint->inet.socket);
	}
}

/*
 * Initializes the socket registry and registers ICMP with IPv4.
 */
int
icmp_init(
	void)
{
	int error;

	/* Starts with no sockets. */
	icmp_sockets = NULL;
	spin_init(&icmp_registry_lock, LOCK_RANK_SOCKET_REGISTRY,
	    "ICMP socket registry");

	/* And no path MTU learnt. */
	spin_init(&icmp_path_lock, LOCK_RANK_NETWORK, "ICMP paths");
	kern_memset(icmp_paths, 0, sizeof(icmp_paths));

	/* Receives ICMP packets from IPv4. */

	/* Reports why the registration failed. */
	error = ipv4_protocol_register(IPPROTO_ICMP, icmp_input);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Converts a socket to its ICMP endpoint. */
static struct icmp_endpoint *
icmp_endpoint(
	struct socket *socket)
{
	return (struct icmp_endpoint *)socket;
}

/* Binds the socket to a local address. */
static int
icmp_bind(
	struct socket *socket,
	const struct sockaddr *address,
	socklen_t length)
{
	struct icmp_endpoint *endpoint;
	int error;

	endpoint = icmp_endpoint(socket);

	/* Reports why the bind failed. */
	error = inet_socket_bind(&endpoint->inet, address, length);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Sets the remote address the socket sends to and receives from. */
static int
icmp_connect(
	struct socket *socket,
	const struct sockaddr *address,
	socklen_t length,
	unsigned io_flags)
{
	struct icmp_endpoint *endpoint;
	int error;

	(void)io_flags;

	endpoint = icmp_endpoint(socket);

	/* Reports why the connect failed. */
	error = inet_socket_connect(&endpoint->inet, address, length);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Sends an ICMP message, filling in its checksum. */
static ssize_t
icmp_sendto(
	struct socket *socket,
	const void *buffer,
	size_t length,
	int flags,
	const struct sockaddr *address,
	socklen_t address_length)
{
	int alloc_error;
	struct icmp_endpoint *endpoint;
	struct sockaddr_in destination_address;
	struct packet_buf *packet;
	struct net_device *device;
	uint8_t *payload;
	uint32_t destination;
	uint16_t checksum;
	ssize_t sent;
	int error;

	endpoint = icmp_endpoint(socket);

	/* Rejects unsupported flags, a missing buffer, or a headerless message. */
	if ((flags & ~(MSG_DONTWAIT | MSG_NOSIGNAL)) != 0 ||
	    buffer == NULL ||
	    length < sizeof(struct icmp_wire))
		return -EINVAL;

	/* An ICMPv6 socket sends over IPv6. */
	if (endpoint->inet.family == AF_INET6) {
		sent = icmp6_sendto(endpoint, buffer, length, address, address_length);
		if (sent < 0)
			return sent;
		return sent;
	}

	/* Takes the destination from the address, else from the connection. */
	if (address != NULL) {
		if (address_length < sizeof(destination_address) ||
		    address->sa_family != AF_INET)
			return -EINVAL;
		kern_memcpy(&destination_address, address, sizeof(destination_address));
		destination = net_ntohl(destination_address.sin_addr.s_addr);
	} else if (endpoint->inet.inet_flags & INET_SOCKET_CONNECTED) {
		destination = endpoint->inet.remote_address;
	} else {
		return -EDESTADDRREQ;
	}

	/* Copies the message into a packet of the class its length needs. */
	packet = packet_buf_alloc_for(PACKET_BUF_DEFAULT_HEADROOM, length, 0, &alloc_error);
	if (packet == NULL)
		return -alloc_error;
	payload = packet_buf_append(packet, length);
	if (payload == NULL) {
		packet_buf_free(packet);
		return -EMSGSIZE;
	}

	kern_memcpy(payload, buffer, length);

	/* Computes the checksum over the message with the field cleared. */
	payload[2] = 0;
	payload[3] = 0;
	checksum = net_checksum(payload, length);
	payload[2] = (uint8_t)(checksum >> 8);
	payload[3] = (uint8_t)checksum;

	/* Sends through the bound interface, or the routed one. */
	if (endpoint->inet.ifindex != 0)
		device = net_device_find_by_index_ref(endpoint->inet.ifindex);
	else
		device = NULL;
	packet->traffic_class = inet_socket_send_class(&endpoint->inet, 0);
	error = ipv4_output(device, destination, IPPROTO_ICMP, packet);
	net_device_release(device);

	/* Reports the sent length or the error. */
	if (error == 0)
		return (ssize_t)length;
	return -error;
}

/* Receives one queued ICMP packet with its IP header. */
static ssize_t
icmp_recvfrom(
	struct socket *socket,
	void *buffer,
	size_t length,
	int flags,
	struct sockaddr *address,
	socklen_t *address_length)
{
	struct socket_receive_info info;
	ssize_t result;

	/* The message, what it came with not asked for. */
	result = icmp_recvfrom_info(socket, buffer, length, flags, address, address_length, &info);
	return result;
}

/*
 * Takes the next queued message: as much of it as fits, its sender, and
 * what it kept of what it came with (the hop limit, the traffic class,
 * the time it was queued) for a socket that asked for it.
 */
static ssize_t
icmp_recvfrom_info(
	struct socket *socket,
	void *buffer,
	size_t length,
	int flags,
	struct sockaddr *address,
	socklen_t *address_length,
	struct socket_receive_info *info)
{
	struct packet_buf *packet;
	size_t copied;
	socklen_t actual;
	socklen_t output;
	ssize_t result;
	int error;

	/* Nothing is given unless the message kept it. */
	socket_receive_info_clear(info);

	/* Rejects unsupported flags. */
	if ((flags & ~(MSG_DONTWAIT | MSG_TRUNC)) != 0)
		return -EOPNOTSUPP;

	/* Takes the next queued packet. */
	error = socket_dequeue_packet(socket, flags & MSG_DONTWAIT, &packet);
	if (error != 0)
		return -error;

	/* Copies as much of the packet as fits. */
	if (length < packet->length)
		copied = length;
	else
		copied = packet->length;
	kern_memcpy(buffer, packet->data, copied);

	/* Copies the source address, reporting its full length. */
	if (address != NULL && address_length != NULL) {
		actual = packet->source_length;
		if (*address_length < actual)
			output = *address_length;
		else
			output = actual;
		kern_memcpy(address, packet->source_address, output);
		*address_length = actual;
	}

	/* What it kept of what it came with. */
	socket_receive_info_take(packet, info);

	/* With MSG_TRUNC the full packet length is reported instead. */
	if ((flags & MSG_TRUNC) != 0)
		result = (ssize_t)packet->length;
	else
		result = (ssize_t)copied;
	packet_buf_free(packet);

	/* Reports the received length. */
	return result;
}

/*
 * Sets an option: IPV6_RECVHOPLIMIT of an ICMPv6 socket, or the ones every
 * inet socket takes (IPV6_V6ONLY, SO_BINDTODEVICE, the traffic class
 * options).
 */
static int
icmp_setsockopt(
	struct socket *socket,
	int level,
	int option,
	const void *value,
	socklen_t length)
{
	struct icmp_endpoint *endpoint;
	int enabled;
	int error;

	/* The hop limit of each message, asked for or not. */
	endpoint = icmp_endpoint(socket);
	if (level == IPPROTO_IPV6 && option == IPV6_RECVHOPLIMIT) {
		if (endpoint->inet.family != AF_INET6)
			return ENOPROTOOPT;
		if (value == NULL || length != sizeof(enabled))
			return EINVAL;
		kern_memcpy(&enabled, value, sizeof(enabled));
		endpoint->receive_hop_limit = enabled != 0;
		return 0;
	}

	/* The inet socket's options; one it does not know is no option of this socket's (as before it had any). */
	error = inet_socket_setsockopt(&endpoint->inet, level, option, value, length);
	if (error == EOPNOTSUPP)
		return ENOPROTOOPT;
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reads an option: IPV6_RECVHOPLIMIT of an ICMPv6 socket, or the ones
 * every inet socket takes.
 */
static int
icmp_getsockopt(
	struct socket *socket,
	int level,
	int option,
	void *value,
	socklen_t *length)
{
	struct icmp_endpoint *endpoint;
	int enabled;
	int error;

	/* Whether the hop limit of each message was asked for. */
	endpoint = icmp_endpoint(socket);
	if (level == IPPROTO_IPV6 && option == IPV6_RECVHOPLIMIT) {
		if (endpoint->inet.family != AF_INET6)
			return ENOPROTOOPT;
		if (value == NULL || length == NULL || *length < sizeof(enabled))
			return EINVAL;
		enabled = endpoint->receive_hop_limit != 0;
		kern_memcpy(value, &enabled, sizeof(enabled));
		*length = sizeof(enabled);
		return 0;
	}

	/* The inet socket's options; one it does not know is no option of this socket's. */
	error = inet_socket_getsockopt(&endpoint->inet, level, option, value, length);
	if (error == EOPNOTSUPP)
		return ENOPROTOOPT;
	if (error != 0)
		return error;

	/* Succeeded: the value is given. */
	return 0;
}

/* Reports the socket's local address. */
static int
icmp_getsockname(
	struct socket *socket,
	struct sockaddr *address,
	socklen_t *length)
{
	struct icmp_endpoint *endpoint;
	int error;

	endpoint = icmp_endpoint(socket);

	/* Reports why the lookup failed. */
	error = inet_socket_getsockname(&endpoint->inet, address, length);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports the socket's remote address. */
static int
icmp_getpeername(
	struct socket *socket,
	struct sockaddr *address,
	socklen_t *length)
{
	struct icmp_endpoint *endpoint;
	int error;

	endpoint = icmp_endpoint(socket);

	/* Reports why the lookup failed. */
	error = inet_socket_getpeername(&endpoint->inet, address, length);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Unregisters and frees an ICMP socket. */
static void
icmp_close(
	struct socket *socket)
{
	struct icmp_endpoint *endpoint;
	struct icmp_endpoint **link;
	unsigned long irq;

	endpoint = icmp_endpoint(socket);

	/* Unlinks the endpoint from the registry. */
	irq = spin_lock_irqsave(&icmp_registry_lock);

	for (link = &icmp_sockets; *link != NULL; link = &(*link)->next) {
		if (*link == endpoint) {
			*link = endpoint->next;
			break;
		}
	}

	spin_unlock_irqrestore(&icmp_registry_lock, irq);

	kern_free(endpoint);
}

/* Queues a copy of a received packet on every matching raw socket. */
static void
icmp_deliver(
	struct packet_buf *packet,
	uint32_t source,
	uint32_t destination)
{
	struct icmp_endpoint *endpoint;
	struct icmp_endpoint *snapshot[SOCKET_BROADCAST_MAX];
	struct packet_buf *copy;
	struct sockaddr_in address;
	unsigned count;
	unsigned index;
	unsigned long irq;
	int referenced;

	count = 0;

	/* References every socket under the registry lock. */
	irq = spin_lock_irqsave(&icmp_registry_lock);

	for (endpoint = icmp_sockets; endpoint != NULL; endpoint = endpoint->next) {
		/* Stops at a full snapshot, which creation keeps from happening. */
		if (count >= SOCKET_BROADCAST_MAX)
			break;

		/* Skips an ICMPv6 socket, and one whose closing has begun. */
		if (endpoint->inet.family != AF_INET)
			continue;
		referenced = socket_tryref(&endpoint->inet.socket);
		if (!referenced)
			continue;

		/* Keeps the referenced socket in the snapshot. */
		snapshot[count] = endpoint;
		count++;
	}

	spin_unlock_irqrestore(&icmp_registry_lock, irq);

	/* Queues a copy on each socket whose address filters match. */
	for (index = 0; index < count; index++) {
		/* Skips a socket bound or connected to other addresses. */
		endpoint = snapshot[index];
		if (endpoint->inet.local_address != 0 &&
		    endpoint->inet.local_address != destination) {
			socket_release(&endpoint->inet.socket);
			continue;
		}

		if ((endpoint->inet.inet_flags & INET_SOCKET_CONNECTED) &&
		    endpoint->inet.remote_address != source) {
			socket_release(&endpoint->inet.socket);
			continue;
		}

		/* Copies the packet from its IP header on. */
		if (packet->l3_offset == PACKET_OFFSET_NONE ||
		    packet->l3_length == 0) {
			socket_release(&endpoint->inet.socket);
			continue;
		}

		copy = packet_buf_copy_region(packet, packet->l3_offset,
		    packet->l3_length);
		if (copy == NULL) {
			socket_release(&endpoint->inet.socket);
			continue;
		}

		copy->l3_offset = 0;
		copy->l3_length = packet->l3_length;
		if (packet->l4_offset >= packet->l3_offset)
			copy->l4_offset = (uint16_t)(packet->l4_offset - packet->l3_offset);
		else
			copy->l4_offset = PACKET_OFFSET_NONE;

		/* Names the sender in the copy's source address. */
		kern_memset(&address, 0, sizeof(address));
		address.sin_family = AF_INET;
		address.sin_addr.s_addr = net_htonl(source);
		kern_memcpy(copy->source_address, &address, sizeof(address));
		copy->source_length = sizeof(address);

		/* Keeps what the socket asked to be given of it (IP_RECVTOS, SO_TIMESTAMP), and queues the copy. */
		inet_socket_receive_note(&endpoint->inet, packet, copy);
		(void)socket_enqueue_packet(&endpoint->inet.socket, copy);
		socket_release(&endpoint->inet.socket);
	}
}

/* Receives an ICMP packet: delivers it to sockets and answers an echo. */
static int
icmp_input(
	struct packet_buf *packet,
	uint32_t source,
	uint32_t destination)
{
	struct icmp_wire *icmp;
	uint16_t checksum;
	int error;
	int own;

	/* Drops a short or corrupt message. */
	if (packet == NULL ||
	    packet->length < sizeof(*icmp) ||
	    net_checksum(packet->data, packet->length) != 0) {
		packet_buf_free(packet);
		return EINVAL;
	}

	/* Offers the message to the raw sockets. */
	icmp_deliver(packet, source, destination);

	/* Turns an echo request into a reply and sends it back. */
	icmp = (struct icmp_wire *)packet->data;
	if (icmp->type == ICMP_ECHO_REQUEST && icmp->code == 0) {
		icmp->type = ICMP_ECHO_REPLY;
		icmp->checksum[0] = 0;
		icmp->checksum[1] = 0;
		checksum = net_checksum(packet->data, packet->length);
		wire_put16(icmp->checksum, checksum);

		/*
		 * Answers from the address the request was sent to, so the
		 * asker recognizes the reply even when it came round the
		 * loopback device; a broadcast request is answered from the
		 * device's own address.
		 */
		own = inet_address_is_local(destination);
		if (own) {
			error = ipv4_output_from(packet->device, source,
			    IPPROTO_ICMP, destination, packet);
		} else {
			error = ipv4_output(packet->device, source, IPPROTO_ICMP,
			    packet);
		}

		/* Reports why the reply could not be sent. */
		if (error != 0)
			return error;

		/* Succeeded: the reply is on its way. */
		return 0;
	}

	/* A fragmentation needed may lower a TCP connection's path MTU. */
	if (icmp->type == ICMP_UNREACHABLE && icmp->code == ICMP_UNREACHABLE_NEEDS_FRAGMENT)
		icmp_needs_fragment(packet);

	/* Drops every other message once read. */
	packet_buf_free(packet);

	/* Reports the consumed message. */
	return 0;
}

/*
 * Reads a fragmentation needed (RFC 1191 section 4): the next hop's MTU
 * and the start of the packet it refused, which has to be a TCP segment
 * this host sent that one of its connections has not seen acknowledged
 * (RFC 5927 section 4.1; tcp4_path_mtu_quotes_segment).  Then the
 * destination's path MTU is kept, and its connections cut their segments
 * to it.  A message that says nothing it can check, or an MTU no smaller
 * than the packet refused, is ignored.  The caller frees the packet.
 */
static void
icmp_needs_fragment(
	const struct packet_buf *packet)
{
	const struct ipv4_wire *inner;
	const uint8_t *quoted;
	uint32_t source;
	uint32_t destination;
	uint32_t sequence;
	uint16_t source_port;
	uint16_t destination_port;
	unsigned header_length;
	unsigned total_length;
	unsigned mtu;
	unsigned index;
	int own;
	int answers;
	int lowered;

	/* The ICMP header, the next hop's MTU, and an IPv4 header after them. */
	if (packet->length < ICMP_ERROR_HEADER + sizeof(*inner))
		return;

	/* Reads the inner IPv4 header and its length. */
	inner = (const struct ipv4_wire *)(packet->data + ICMP_ERROR_HEADER);
	header_length = (unsigned)(inner->version_ihl & 0x0fU) * 4U;
	if ((inner->version_ihl >> 4) != 4U || header_length < sizeof(*inner))
		return;

	/* A TCP segment, of which the ports and sequence number are quoted. */
	if (inner->protocol != IPPROTO_TCP ||
	    packet->length < ICMP_ERROR_HEADER + header_length + ICMP_QUOTED_TCP)
		return;
	quoted = packet->data + ICMP_ERROR_HEADER + header_length;
	source = wire_get32(inner->source);
	destination = wire_get32(inner->destination);
	source_port = wire_get16(quoted);
	destination_port = wire_get16(quoted + 2);
	sequence = wire_get32(quoted + 4);

	/* Only a packet this host sent is its path to learn. */
	own = inet_address_is_local(source);
	if (!own)
		return;

	/*
	 * The next hop's MTU, or with none given the plateau below the size
	 * of the packet refused; never under the least taken.
	 */
	total_length = wire_get16(inner->total_length);
	mtu = wire_get16(packet->data + 6);
	if (mtu == 0) {
		for (index = 0; index < sizeof(icmp_mtu_plateaus) / sizeof(icmp_mtu_plateaus[0]); index++) {
			if (icmp_mtu_plateaus[index] < total_length) {
				mtu = icmp_mtu_plateaus[index];
				break;
			}
		}
	}

	/* A plateau below the floor is raised to the floor. */
	if (mtu < ICMP_PATH_MTU_MIN)
		mtu = ICMP_PATH_MTU_MIN;

	/* An MTU that would have carried the packet refused says nothing. */
	if (mtu >= total_length)
		return;

	/* Only for a segment one of the connections still waits on. */
	answers = tcp4_path_mtu_quotes_segment(source, destination, source_port, destination_port, sequence);
	if (!answers)
		return;

	/* Kept for the destination, and its connections cut their segments to it. */
	lowered = icmp_path_mtu_note(destination, mtu);
	if (lowered)
		tcp4_path_mtu_lowered(destination, mtu);
}

/*
 * Keeps a destination's path MTU for ICMP_PATH_MTU_MS, in its entry, a
 * free one, or the one that runs out first.  Reports whether it is lower
 * than what was kept (an estimate still kept and no larger stays).
 */
static int
icmp_path_mtu_note(
	uint32_t destination,
	unsigned mtu)
{
	unsigned long irq;
	unsigned index;
	unsigned slot;
	uint64_t now;
	int lowered;

	/* The destination's entry, a free one, or the one that runs out first. */
	now = kern_ticks_to_ms(clock_ticks());
	irq = spin_lock_irqsave(&icmp_path_lock);

	slot = 0U;
	for (index = 0U; index < ICMP_PATHS_MAX; index++) {
		if (icmp_paths[index].destination == destination && icmp_paths[index].expires_ms != 0U) {
			slot = index;
			break;
		}

		/* An entry that runs out sooner is the one to reuse. */
		if (icmp_paths[index].expires_ms < icmp_paths[slot].expires_ms)
			slot = index;
	}

	/* An estimate that is still held and no larger stays as it is. */
	lowered = 1;
	if (icmp_paths[slot].destination == destination &&
	    now < icmp_paths[slot].expires_ms &&
	    icmp_paths[slot].mtu <= mtu)
		lowered = 0;

	/* The path's MTU, for a while. */
	if (lowered) {
		icmp_paths[slot].destination = destination;
		icmp_paths[slot].mtu = mtu;
		icmp_paths[slot].expires_ms = now + ICMP_PATH_MTU_MS;
	}

	spin_unlock_irqrestore(&icmp_path_lock, irq);

	/* Reports whether it was learnt. */
	return lowered;
}

/* Gives the MTU of the IPv4 path to a destination: the link's, or less while a fragmentation needed said so. */
unsigned
icmp_path_mtu(
	uint32_t destination,
	unsigned link_mtu)
{
	unsigned long irq;
	unsigned index;
	unsigned mtu;
	uint64_t now;

	/* A remembered path. */
	now = kern_ticks_to_ms(clock_ticks());
	mtu = link_mtu;
	irq = spin_lock_irqsave(&icmp_path_lock);

	for (index = 0U; index < ICMP_PATHS_MAX; index++) {
		if (icmp_paths[index].expires_ms == 0U || now >= icmp_paths[index].expires_ms)
			continue;

		/* Lowers the MTU to the entry that matches the destination. */
		if (icmp_paths[index].destination == destination && icmp_paths[index].mtu < mtu)
			mtu = icmp_paths[index].mtu;
	}

	spin_unlock_irqrestore(&icmp_path_lock, irq);

	/* Succeeded: the MTU. */
	return mtu;
}

/*
 * Allocates a raw ICMP or ICMPv6 socket and registers it for delivery,
 * unless the delivery snapshot is already as large as it can be.
 */
static int
icmp_register(
	int protocol,
	struct socket **result)
{
	struct icmp_endpoint *endpoint;
	struct icmp_endpoint *other;
	unsigned registered;
	unsigned long irq;

	/* Allocates the endpoint as a raw internet socket. */
	endpoint = kern_calloc(1, sizeof(*endpoint));
	if (endpoint == NULL)
		return ENOMEM;
	inet_socket_object_init(&endpoint->inet, SOCK_RAW, protocol, &icmp_ops);

	/* Registers it while the snapshot can still hold it. */
	irq = spin_lock_irqsave(&icmp_registry_lock);

	/* Counts the sockets already registered. */
	registered = 0;
	for (other = icmp_sockets; other != NULL; other = other->next)
		registered++;

	/* Links the new socket while the snapshot can still hold it. */
	if (registered < SOCKET_BROADCAST_MAX) {
		endpoint->next = icmp_sockets;
		icmp_sockets = endpoint;
	}

	spin_unlock_irqrestore(&icmp_registry_lock, irq);

	/* Refuses a socket the delivery could not reach. */
	if (registered >= SOCKET_BROADCAST_MAX) {
		kern_free(endpoint);
		return ENFILE;
	}

	*result = &endpoint->inet.socket;

	/* Succeeded: the registered socket. */
	return 0;
}

/*
 * Sends an ICMPv6 message from a raw ICMPv6 socket: to the
 * address given or the peer, out of the bound interface or the one a
 * link-local or group destination's scope names, from the bound address
 * or the one chosen; the checksum is filled in.
 */
static ssize_t
icmp6_sendto(
	struct icmp_endpoint *endpoint,
	const void *buffer,
	size_t length,
	const struct sockaddr *address,
	socklen_t address_length)
{
	int alloc_error;
	struct sockaddr_in6 output;
	struct in6_addr destination;
	struct packet_buf *packet;
	struct net_device *device;
	const struct in6_addr *source;
	uint8_t *payload;
	unsigned scope;
	unsigned ifindex;
	int unspecified;
	int mapped;
	int linklocal;
	int multicast;
	int error;

	/* Takes the destination from the address, else from the connection. */
	if (address != NULL) {
		if (address_length < sizeof(output) || address->sa_family != AF_INET6)
			return -EINVAL;
		kern_memcpy(&output, address, sizeof(output));
		destination = output.sin6_addr;
		scope = output.sin6_scope_id;
	} else if (endpoint->inet.inet_flags & INET_SOCKET_CONNECTED) {
		destination = endpoint->inet.remote6;
		scope = endpoint->inet.scope6;
	} else {
		return -EDESTADDRREQ;
	}

	/* A specific destination; an IPv4-mapped one is not for ICMPv6. */
	unspecified = in6_is_unspecified(&destination);
	if (unspecified)
		return -EADDRNOTAVAIL;
	mapped = in6_is_v4mapped(&destination);
	if (mapped)
		return -EAFNOSUPPORT;

	/* The interface: the bound one, or the scope of a destination on a link. */
	ifindex = endpoint->inet.ifindex;
	linklocal = in6_is_linklocal(&destination);
	multicast = in6_is_multicast(&destination);
	if (ifindex == 0 &&
	    (linklocal ||
	     multicast))
		ifindex = scope;
	if (ifindex == 0 && linklocal)
		return -EINVAL;

	/* The device of that interface, held for the send. */
	device = NULL;
	if (ifindex != 0) {
		device = net_device_find_by_index_ref(ifindex);
		if (device == NULL)
			return -ENXIO;
	}

	/* Copies the message into a packet of the class its length needs. */
	packet = packet_buf_alloc_for(PACKET_BUF_DEFAULT_HEADROOM, length, 0, &alloc_error);
	if (packet == NULL) {
		if (device != NULL)
			net_device_release(device);
		return -alloc_error;
	}

	payload = packet_buf_append(packet, length);
	if (payload == NULL) {
		packet_buf_free(packet);
		if (device != NULL)
			net_device_release(device);
		return -EMSGSIZE;
	}

	kern_memcpy(payload, buffer, length);

	/* Sends it from the bound address, or the chosen one, with the checksum filled in. */
	source = NULL;
	unspecified = in6_is_unspecified(&endpoint->inet.local6);
	if (!unspecified)
		source = &endpoint->inet.local6;
	packet->traffic_class = inet_socket_send_class(&endpoint->inet, 1);
	error = icmp6_send(device, source, &destination, 0U, packet);
	if (device != NULL)
		net_device_release(device);
	if (error != 0)
		return -error;

	/* Succeeded: the sent length. */
	return (ssize_t)length;
}

/* Tells whether a raw ICMPv6 socket's bound and connected addresses take a message. */
static int
icmp6_accepts(
	const struct icmp_endpoint *endpoint,
	const struct in6_addr *source,
	const struct in6_addr *destination)
{
	int unspecified;
	int same;

	/* A socket bound to another address. */
	unspecified = in6_is_unspecified(&endpoint->inet.local6);
	same = in6_equal(&endpoint->inet.local6, destination);
	if (!unspecified && !same)
		return 0;

	/* A socket connected to another peer. */
	if ((endpoint->inet.inet_flags & INET_SOCKET_CONNECTED) != 0) {
		same = in6_equal(&endpoint->inet.remote6, source);
		if (!same)
			return 0;
	}

	/* Succeeded: the socket takes it. */
	return 1;
}
