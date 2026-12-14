/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_NETPACKET_PACKET_H
#define LIBC_NETPACKET_PACKET_H

#include <stddef.h>
#include <stdint.h>
#include <uapi/socket.h>

/*
 * The AF_PACKET address under its Linux name.  The kernel and the C library
 * use struct sockaddr_l2 (sl2_ members, uint32_t index); this is the same 20
 * bytes with the members Linux programs expect.
 */
struct sockaddr_ll {
	sa_family_t sll_family;
	uint16_t sll_protocol;
	int sll_ifindex;
	uint16_t sll_hatype;
	uint8_t sll_pkttype;
	uint8_t sll_halen;
	uint8_t sll_addr[8];
};

_Static_assert(
	sizeof(struct sockaddr_ll) == sizeof(struct sockaddr_l2),
	"struct sockaddr_ll must be as large as struct sockaddr_l2");
_Static_assert(
	offsetof(struct sockaddr_ll, sll_family) ==
	offsetof(struct sockaddr_l2, sl2_family),
	"sll_family must match sl2_family");
_Static_assert(
	offsetof(struct sockaddr_ll, sll_protocol) ==
	offsetof(struct sockaddr_l2, sl2_protocol),
	"sll_protocol must match sl2_protocol");
_Static_assert(
	offsetof(struct sockaddr_ll, sll_ifindex) ==
	offsetof(struct sockaddr_l2, sl2_ifindex),
	"sll_ifindex must match sl2_ifindex");
_Static_assert(
	offsetof(struct sockaddr_ll, sll_hatype) ==
	offsetof(struct sockaddr_l2, sl2_hatype),
	"sll_hatype must match sl2_hatype");
_Static_assert(
	offsetof(struct sockaddr_ll, sll_pkttype) ==
	offsetof(struct sockaddr_l2, sl2_pkttype),
	"sll_pkttype must match sl2_pkttype");
_Static_assert(
	offsetof(struct sockaddr_ll, sll_halen) ==
	offsetof(struct sockaddr_l2, sl2_halen),
	"sll_halen must match sl2_halen");
_Static_assert(
	offsetof(struct sockaddr_ll, sll_addr) ==
	offsetof(struct sockaddr_l2, sl2_addr),
	"sll_addr must match sl2_addr");

/* sll_pkttype.  The kernel does not make PACKET_OTHERHOST; the value is Linux's. */
#define PACKET_HOST	L2_PACKET_HOST
#define PACKET_BROADCAST	L2_PACKET_BROADCAST
#define PACKET_MULTICAST	L2_PACKET_MULTICAST
#define PACKET_OTHERHOST	3
#define PACKET_OUTGOING	L2_PACKET_OUTGOING

#endif
